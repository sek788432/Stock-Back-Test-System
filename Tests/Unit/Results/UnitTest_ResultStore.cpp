#include "Bte/Results/ReproducibilityCoordinator.h"
#include "Bte/Results/ResultStore.h"

#include "Bte/Core/Cancellation.h"
#include "Bte/Core/CanonicalJson.h"
#include "Bte/Core/Digest.h"
#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Data/SegmentRetention.h"
#include "Bte/Results/ReproducibilityStore.h"

#include "../Support/ScopedTemporaryDirectory.h"
#include "ReleaseSnapshotTestHooks.h"
#include "ReproducibilityStoreTestHooks.h"
#include "ResultCatalogSummaryIndex.h"
#include "ResultStoreTestHooks.h"
#include "SegmentRetentionTestHooks.h"

#include <gtest/gtest.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

void executeSql(const std::filesystem::path &path, const std::string &sql) {
  sqlite3 *rawDatabase = nullptr;
  ASSERT_EQ(sqlite3_open(path.string().c_str(), &rawDatabase), SQLITE_OK);
  const auto database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      rawDatabase, &sqlite3_close};
  char *rawMessage = nullptr;
  const auto status =
      sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, &rawMessage);
  const auto message =
      rawMessage == nullptr ? std::string{} : std::string{rawMessage};
  sqlite3_free(rawMessage);
  ASSERT_EQ(status, SQLITE_OK) << message;
}

std::int64_t queryInteger(const std::filesystem::path &path,
                          const std::string &sql) {
  sqlite3 *rawDatabase = nullptr;
  EXPECT_EQ(sqlite3_open_v2(path.string().c_str(), &rawDatabase,
                            SQLITE_OPEN_READONLY, nullptr),
            SQLITE_OK);
  const auto database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      rawDatabase, &sqlite3_close};
  sqlite3_stmt *rawStatement = nullptr;
  EXPECT_EQ(sqlite3_prepare_v2(database.get(), sql.c_str(), -1, &rawStatement,
                               nullptr),
            SQLITE_OK);
  const auto statement =
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
          rawStatement, &sqlite3_finalize};
  EXPECT_EQ(sqlite3_step(statement.get()), SQLITE_ROW);
  return sqlite3_column_int64(statement.get(), 0);
}

void appendTestDigestUnsigned(std::string &bytes, const std::uint64_t value) {
  for (int shift = 56; shift >= 0; shift -= 8) {
    bytes.push_back(static_cast<char>((value >> shift) & 0xffU));
  }
}

void appendTestDigestFrame(std::string &bytes, const char tag,
                           const std::string_view value) {
  bytes.push_back(tag);
  appendTestDigestUnsigned(bytes, value.size());
  bytes.append(value);
}

void appendTestDigestInteger(std::string &bytes, const char tag,
                             const std::int64_t value) {
  bytes.push_back(tag);
  appendTestDigestUnsigned(bytes, 8U);
  appendTestDigestUnsigned(bytes, static_cast<std::uint64_t>(value));
}

std::string testValidatedSummaryIndexDigest(
    const std::string_view resultId,
    const bte::results::detail::CatalogSummaryIndexEntry &entry) {
  auto bytes = std::string{};
  appendTestDigestFrame(bytes, 'v', "2");
  appendTestDigestFrame(bytes, 'i', resultId);
  appendTestDigestFrame(bytes, 'a', entry.artifactHash);
  appendTestDigestFrame(bytes, 'n', entry.displayName);
  appendTestDigestFrame(bytes, 'h', entry.canonicalHash);
  appendTestDigestInteger(bytes, 's', entry.status);
  appendTestDigestInteger(bytes, 't', entry.savedUtcMillis);
  appendTestDigestFrame(bytes, 'd', entry.selectionHash);
  appendTestDigestFrame(bytes, 'm', entry.metadataHash);
  return bte::core::sha256(bytes);
}

[[nodiscard]] std::string queryText(const std::filesystem::path &path,
                                    const std::string &sql) {
  sqlite3 *rawDatabase = nullptr;
  if (sqlite3_open_v2(path.string().c_str(), &rawDatabase, SQLITE_OPEN_READONLY,
                      nullptr) != SQLITE_OK) {
    return {};
  }
  const auto database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      rawDatabase, &sqlite3_close};
  sqlite3_stmt *rawStatement = nullptr;
  if (sqlite3_prepare_v2(database.get(), sql.c_str(), -1, &rawStatement,
                         nullptr) != SQLITE_OK) {
    return {};
  }
  const auto statement =
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
          rawStatement, &sqlite3_finalize};
  if (sqlite3_step(statement.get()) != SQLITE_ROW) {
    return {};
  }
  const auto *const value = sqlite3_column_text(statement.get(), 0);
  const auto size = sqlite3_column_bytes(statement.get(), 0);
  if (value == nullptr || size < 0) {
    return {};
  }
  std::string result;
  result.reserve(static_cast<std::size_t>(size));
  for (auto index = 0; index < size; ++index) {
    result.push_back(static_cast<char>(value[index]));
  }
  return result;
}

void executeSqlText(const std::filesystem::path &path, const std::string &sql,
                    const std::string &value) {
  sqlite3 *rawDatabase = nullptr;
  ASSERT_EQ(sqlite3_open(path.string().c_str(), &rawDatabase), SQLITE_OK);
  const auto database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      rawDatabase, &sqlite3_close};
  sqlite3_stmt *rawStatement = nullptr;
  ASSERT_EQ(sqlite3_prepare_v2(database.get(), sql.c_str(), -1, &rawStatement,
                               nullptr),
            SQLITE_OK);
  const auto statement =
      std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>{
          rawStatement, &sqlite3_finalize};
  ASSERT_EQ(sqlite3_bind_text(statement.get(), 1, value.data(),
                              static_cast<int>(value.size()), SQLITE_TRANSIENT),
            SQLITE_OK);
  ASSERT_EQ(sqlite3_step(statement.get()), SQLITE_DONE);
}

[[nodiscard]] bool
rewriteStoredProvenance(const std::filesystem::path &path,
                        const std::function<void(nlohmann::json &)> &mutate) {
  const auto bytes =
      queryText(path, "SELECT canonical_json FROM schema3_provenance");
  auto parsed = bte::core::parseCanonicalJson(bytes);
  if (!parsed.ok()) {
    return false;
  }
  auto provenance = std::move(parsed).value();
  mutate(provenance);
  const auto serialized = bte::core::serializeCanonicalJson(provenance);
  if (!serialized.ok()) {
    return false;
  }
  executeSqlText(path, "UPDATE schema3_provenance SET canonical_json=?1",
                 serialized.value());
  return true;
}

[[nodiscard]] bool rewriteVerificationEvidence(
    const std::filesystem::path &path,
    const std::function<void(nlohmann::json &)> &mutate) {
  std::ifstream input{path, std::ios::binary};
  if (!input) {
    return false;
  }
  const std::string bytes{std::istreambuf_iterator<char>{input},
                          std::istreambuf_iterator<char>{}};
  auto parsed = bte::core::parseCanonicalJson(bytes);
  if (!parsed.ok()) {
    return false;
  }
  auto document = std::move(parsed).value();
  mutate(document);
  document.erase("integrityHash");
  auto integrityBytes = bte::core::serializeCanonicalJson(document);
  if (!integrityBytes.ok()) {
    return false;
  }
  document["integrityHash"] = bte::core::sha256(integrityBytes.value());
  auto serialized = bte::core::serializeCanonicalJson(document);
  if (!serialized.ok()) {
    return false;
  }
  std::ofstream output{path, std::ios::binary | std::ios::trunc};
  if (!output) {
    return false;
  }
  output.write(serialized.value().data(),
               static_cast<std::streamsize>(serialized.value().size()));
  return output.good();
}

class ResultStoreFixture : public testing::Test {
protected:
  void SetUp() override {
    root_ = temporaryDirectory_.path();
    std::filesystem::create_directories(root_ / "Source");
    std::ofstream source{root_ / "Source" / "SYN.csv"};
    source << "symbol,ts,open,high,low,close,volume,schemaName\n"
              "SYN,2024-01-01 23:00:00+00:00,100,102,99,101,1200,ohlcv-1h\n"
              "SYN,2024-01-02 00:00:00+00:00,101,103,100,102,2300,ohlcv-1h\n";
    source.close();
    auto built = bte::data::buildReleaseSnapshot({
        .sourceDirectory = root_ / "Source",
        .storeDirectory = root_ / "Data",
        .symbols = {"SYN"},
        .rowsPerSegment = 1,
        .calendarHash = std::string(64, 'a'),
        .splitManifestHash = std::string(64, 'b'),
    });
    ASSERT_TRUE(built.ok()) << built.error().message;
    auto reader = bte::data::ReleaseSnapshotReader::open(
        root_ / "Data", built.value().snapshotId);
    ASSERT_TRUE(reader.ok()) << reader.error().message;
    auto selected = reader.value()->select({
        .symbols = {"SYN"},
        .range = {.start = timestamp("2024-01-01 23:00:00+00:00"),
                  .end = timestamp("2024-01-02 01:00:00+00:00")},
        .timeframe = "ohlcv-1h",
    });
    ASSERT_TRUE(selected.ok()) << selected.error().message;
    selection_ = std::move(selected).value().identity;
  }

  void TearDown() override {
    bte::results::testing::clearFailure();
    bte::results::testing::clearReproducibilitySystemCallFailure();
  }

  static bte::core::Timestamp timestamp(const std::string &text) {
    return bte::core::time::parseIso8601(text).value();
  }

  [[nodiscard]] bte::results::RunDescriptor descriptor() const {
    return {
        .universe = {"SYN"},
        .range = {.start = timestamp("2024-01-01 23:00:00+00:00"),
                  .end = timestamp("2024-01-02 01:00:00+00:00")},
        .initialCapitalMicrodollars = 100'000'000,
        .strategyId = "starter",
        .strategyHash = std::string(64, 'c'),
        .dataSelection = selection_,
        .provenance = {},
    };
  }

  [[nodiscard]] bte::results::RunDescriptor schemaThreeDescriptor() const {
    using namespace bte;
    auto value = descriptor();
    value.schemaVersion = 3;
    auto &provenance = value.provenance;
    provenance.engineBuild = "fixture-build-1";
    provenance.timeframe = selection_.timeframe;
    provenance.costProfile = "retailUsEquityV1";
    provenance.commissionRatePartsPerBillion = 0;
    provenance.slippageRatePartsPerBillion = 10'000'000;
    provenance.seed = 0;
    provenance.strategyMode = results::StrategyMode::python;
    provenance.apiVersion = "1";
    provenance.templateVersion = "sma-cross-v1";
    provenance.canonicalParametersJson =
        R"({"fast_period":2,"quantity":1,"slow_period":3})";
    provenance.sourceUtf8 =
        "def create_strategy(params):\n    return Strategy()\n";
    provenance.sourceHash = core::sha256(provenance.sourceUtf8);
    value.strategyHash = provenance.sourceHash;

    const auto numpyHash = std::string(64, 'd');
    const auto stockbtHash = std::string(64, 'e');
    const auto installedHash = std::string(64, 'f');
    const auto components = nlohmann::json::array({
        {{"artifactSha256", numpyHash},
         {"name", "numpy"},
         {"licenses", nlohmann::json::array({"BSD-3-Clause"})},
         {"upstreamUrl", "https://example.invalid/numpy"},
         {"version", "2.5.4"}},
        {{"artifactSha256", stockbtHash},
         {"name", "stockbt"},
         {"licenses", nlohmann::json::array({"Apache-2.0"})},
         {"upstreamUrl", "project-owned"},
         {"version", "1"}},
    });
    const auto manifest = nlohmann::json{
        {"architecture", "arm64"},
        {"components", components},
        {"installedFiles",
         nlohmann::json::array(
             {{{"path", "python/bin/python3"}, {"sha256", installedHash}}})},
        {"platform", "macos"},
        {"profileBuilderVersion", "fixture-builder-1"},
        {"profileId", "fixture-profile"},
        {"pythonAbi", "cp314"},
        {"pythonExecutable", "python/bin/python3"},
        {"pythonVersion", "3.14.9"},
        {"schemaVersion", std::uint64_t{1}},
        {"stockbtApiVersion", "1"},
        {"stockbtSourceSha256", stockbtHash},
    };
    const auto canonicalManifest = core::serializeCanonicalJson(manifest);
    EXPECT_TRUE(canonicalManifest.ok());
    provenance.runtime = results::RuntimeProfileProvenance{
        .profileId = "fixture-profile",
        .canonicalManifestJson = canonicalManifest.value(),
        .manifestHash = core::sha256(canonicalManifest.value()),
        .pythonVersion = "3.14.9",
        .pythonAbi = "cp314",
        .packages =
            {{.name = "numpy", .version = "2.5.4", .artifactHash = numpyHash},
             {.name = "stockbt", .version = "1", .artifactHash = stockbtHash}},
        .stockbtSourceHash = stockbtHash,
    };
    for (const auto *key :
         {"aggregationPolicy", "costs", "dataSelection", "engineBuild",
          "numericPolicy", "runtimeProfile", "runtimePackages", "seed",
          "strategyApi", "strategyArtifact", "strategyMode", "strategyTemplate",
          "timeframe"}) {
      provenance.provenanceAvailability.emplace(
          key, results::ProvenanceAvailabilityState::recorded);
    }
    return value;
  }

  [[nodiscard]] bte::results::RunDescriptor tradingDescriptor() const {
    auto value = descriptor();
    value.schemaVersion = 4;
    value.strategyId = "manual-trading";
    value.trading = bte::results::TradingDescriptor{
        .startMode = bte::results::TradingStartMode::selectedDate,
        .resolvedStartBarIndex = 0,
        .resolvedStartTimestamp = timestamp("2024-01-01 23:00:00+00:00"),
        .initialCapitalMicrodollars = value.initialCapitalMicrodollars,
        .executionTimeframe = "ohlcv-1h",
        .pricePolicy = "retail-zero-fee-1bp-adverse",
        .numericPolicy = "fixed-point-v1",
    };
    return value;
  }

  [[nodiscard]] std::vector<bte::results::TradingRecord>
  tradingRecords() const {
    using namespace bte::results;
    const auto time = timestamp("2024-01-01 23:00:00+00:00");
    return {
        {.sequence = 0,
         .timestamp = time,
         .payload =
             TradingPortfolioRecord{.sourceBarIndex = 0,
                                    .cashMicrodollars = 100'000'000,
                                    .positionShares = 0,
                                    .openBasisMicrodollars = 0,
                                    .markPriceNanodollars = 100'000'000'000,
                                    .marketValueMicrodollars = 0,
                                    .equityMicrodollars = 100'000'000,
                                    .realizedPnlMicrodollars = 0,
                                    .unrealizedPnlMicrodollars = 0,
                                    .totalPnlMicrodollars = 0,
                                    .returnPartsPerBillion = 0}},
        {.sequence = 1,
         .timestamp = time,
         .payload =
             TradingTerminalRecord{.reason = TradingTerminalReason::userEnded,
                                   .finalBarIndex = 0}},
    };
  }

  [[nodiscard]] std::vector<bte::results::CanonicalRecord> records() const {
    return {
        {.sequence = 0,
         .timestamp = timestamp("2024-01-01 23:00:00+00:00"),
         .symbol = "SYN",
         .family = bte::results::RecordFamily::portfolio,
         .cashMicrodollars = 100'000'000,
         .marketValueMicrodollars = 0,
         .equityMicrodollars = 100'000'000,
         .pnlMicrodollars = 0,
         .positionShares = 0},
        {.sequence = 1,
         .timestamp = timestamp("2024-01-02 00:00:00+00:00"),
         .symbol = "SYN",
         .family = bte::results::RecordFamily::fill,
         .side = bte::results::OrderSide::buy,
         .quantityShares = 10,
         .priceNanodollars = 101'010'000'000,
         .amountMicrodollars = 1'010'100'000},
        {.sequence = 2,
         .timestamp = timestamp("2024-01-02 00:00:00+00:00"),
         .symbol = "SYN",
         .family = bte::results::RecordFamily::portfolio,
         .cashMicrodollars = 98'989'900'000,
         .marketValueMicrodollars = 1'020'000'000,
         .equityMicrodollars = 100'009'900'000,
         .pnlMicrodollars = 9'900,
         .positionShares = 10},
    };
  }

  [[nodiscard]] bte::core::Result<bte::results::OpenedResult>
  createSchemaThreeResult(bte::results::ResultStore &store,
                          const bte::results::RunDescriptor &value,
                          const bte::results::RunStatus status,
                          const std::string &terminalReason) const {
    auto writer = store.begin(value);
    if (!writer.ok()) {
      return writer.error();
    }
    auto appended = writer.value()->append(records());
    if (!appended.ok()) {
      return appended.error();
    }
    const auto summary =
        status == bte::results::RunStatus::completed
            ? bte::results::FinalSummary{.finalEquityMicrodollars =
                                             100'009'900'000,
                                         .pnlMicrodollars = 9'900}
            : bte::results::FinalSummary{};
    auto finalized =
        writer.value()->finalizeAndPromote(status, summary, terminalReason);
    if (!finalized.ok()) {
      return finalized.error();
    }
    return store.openResult(finalized.value().resultId);
  }

  [[nodiscard]] bte::core::Result<bte::results::FinalizedResult>
  createSchemaThreeDraft(bte::results::ResultStore &store,
                         const bte::results::RunDescriptor &value) const {
    auto writer = store.begin(value);
    if (!writer.ok()) {
      return writer.error();
    }
    auto appended = writer.value()->append(records());
    if (!appended.ok()) {
      return appended.error();
    }
    return writer.value()->finalizeDraft(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  }

  [[nodiscard]] static bte::results::FinalizedResult
  asFinalized(const bte::results::OpenedResult &result) {
    return {.resultId = result.resultId,
            .canonicalResultHash = result.canonicalResultHash};
  }

  bte::test_support::ScopedTemporaryDirectory temporaryDirectory_{
      "bte-result-store"};
  std::filesystem::path root_;
  bte::data::DataSelectionIdentity selection_;
};

TEST_F(ResultStoreFixture, schemaTwoHashMatchesIndependentLiteralOracle) {
  // Python struct.pack/hashlib independently encode the normative frames;
  // the framing contract is specified in Docs/Specs/EngineReplayPnL.md §8.1.
  ASSERT_EQ(selection_.snapshotId,
            "bf5e2533584d2e65312e8d15c03c11c10a4118bfca341ef806a04b38e9596ec6");
  auto canonical = records();
  canonical.push_back({
      .sequence = 3,
      .timestamp = timestamp("2024-01-02 00:00:00+00:00"),
      .symbol = "SYN",
      .family = bte::results::RecordFamily::portfolio,
      .cashMicrodollars = std::numeric_limits<std::int64_t>::min(),
      .marketValueMicrodollars = std::numeric_limits<std::int64_t>::max(),
      .equityMicrodollars = -1,
      .pnlMicrodollars = -256,
      .positionShares = 0,
      .text = "boundary cafe\u0301",
  });
  auto store =
      bte::results::ResultStore::open(root_ / "Oracle", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  for (const auto status : {bte::results::RunStatus::completed,
                            bte::results::RunStatus::interrupted}) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->append(canonical).ok());
    const auto summary =
        status == bte::results::RunStatus::completed
            ? bte::results::FinalSummary{.finalEquityMicrodollars =
                                             100'009'900'000,
                                         .pnlMicrodollars = -256}
            : bte::results::FinalSummary{};
    const auto expected =
        status == bte::results::RunStatus::completed
            ? "b8b436a6dd7fc99a86e40fa2ea04ebe0a3633bf303927147d8cd98f6f0b1e3d7"
            : "5d16a7ba640f51cf7b6dbcc22a1e9299ca230ce66b0c83cf4ced1d101419297"
              "8";
    const auto finalized =
        writer.value()->finalizeDraft(status, summary, "oracle");
    ASSERT_TRUE(finalized.ok()) << finalized.error().message;
    EXPECT_EQ(finalized.value().canonicalResultHash, expected);
    ASSERT_TRUE(store.value()->publishDraft(finalized.value().resultId).ok());
    const auto reopened = store.value()->openResult(finalized.value().resultId);
    ASSERT_TRUE(reopened.ok()) << reopened.error().message;
    EXPECT_EQ(reopened.value().canonicalResultHash, expected);
    EXPECT_EQ(reopened.value().records, canonical);
    EXPECT_EQ(reopened.value().summary, summary);
  }
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationCreatesVerifiedLegacyCopyAndPreservesSource) {
  auto store =
      bte::results::ResultStore::open(root_ / "Migration", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;
  ASSERT_TRUE(store.value()
                  ->renameResult(source.value().resultId, "Legacy result")
                  .ok());
  const auto sourcePath = root_ / "Migration" / "Results" /
                          (source.value().resultId + ".bteresult");
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto sourceBytes = readBytes(sourcePath);
  const auto original = store.value()->openResult(source.value().resultId);
  ASSERT_TRUE(original.ok()) << original.error().message;
  // Independently computed from the schema-2 framing using Python struct and
  // hashlib, then from the schema-3 JCS frames using Python json and hashlib.
  EXPECT_EQ(source.value().canonicalResultHash,
            "6cddbbf4779472999e8bd30acecaae76d89268f87c5f07541eb0034007e2f62a");

  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);

  ASSERT_TRUE(migrated.ok()) << migrated.error().message;
  EXPECT_EQ(migrated.value().canonicalResultHash,
            "0ebf2a63f7e10b3591e77d377aec9e227f503525938f31d1a30a07740de1bf95");
  EXPECT_NE(migrated.value().resultId, source.value().resultId);
  EXPECT_NE(migrated.value().canonicalResultHash,
            source.value().canonicalResultHash);
  const auto copy = store.value()->openResult(migrated.value().resultId);
  ASSERT_TRUE(copy.ok()) << copy.error().message;
  EXPECT_EQ(copy.value().schemaVersion, 3);
  EXPECT_EQ(copy.value().status, original.value().status);
  EXPECT_EQ(copy.value().terminalReason, original.value().terminalReason);
  EXPECT_EQ(copy.value().descriptor.universe,
            original.value().descriptor.universe);
  EXPECT_EQ(copy.value().descriptor.range, original.value().descriptor.range);
  EXPECT_EQ(copy.value().descriptor.initialCapitalMicrodollars,
            original.value().descriptor.initialCapitalMicrodollars);
  EXPECT_EQ(copy.value().descriptor.dataSelection,
            original.value().descriptor.dataSelection);
  EXPECT_EQ(copy.value().records, original.value().records);
  EXPECT_EQ(copy.value().capabilities, original.value().capabilities);
  EXPECT_EQ(copy.value().displayName, "Legacy result");
  EXPECT_FALSE(copy.value().summary.diagnosticsComplete);
  EXPECT_EQ(copy.value().descriptor.provenance.strategyMode,
            bte::results::StrategyMode::legacyUnrecorded);
  EXPECT_EQ(copy.value().descriptor.provenance.canonicalParametersJson, "null");
  ASSERT_TRUE(copy.value().migratedFrom.has_value());
  EXPECT_EQ(copy.value().migratedFrom->resultId, source.value().resultId);
  EXPECT_EQ(copy.value().migratedFrom->canonicalResultHash,
            source.value().canonicalResultHash);
  const auto expectedMigrationSource = bte::results::MigrationSourceIdentity{
      .resultId = source.value().resultId,
      .canonicalResultHash = source.value().canonicalResultHash};
  EXPECT_EQ(*copy.value().migratedFrom, expectedMigrationSource);
  EXPECT_EQ(readBytes(sourcePath), sourceBytes);
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok()) << retention.error().message;
  const auto sourceReferences =
      retention.value()->references(source.value().resultId);
  const auto copyReferences =
      retention.value()->references(migrated.value().resultId);
  ASSERT_TRUE(sourceReferences.ok()) << sourceReferences.error().message;
  ASSERT_TRUE(copyReferences.ok()) << copyReferences.error().message;
  EXPECT_EQ(copyReferences.value(), sourceReferences.value());

  const auto reopenedSource =
      store.value()->openResult(source.value().resultId);
  ASSERT_TRUE(reopenedSource.ok()) << reopenedSource.error().message;
  EXPECT_EQ(reopenedSource.value().canonicalResultHash,
            source.value().canonicalResultHash);
  EXPECT_EQ(reopenedSource.value().records, records());
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationFailuresPreserveSourceAndRemoveStagingCopy) {
  auto store = bte::results::ResultStore::open(root_ / "MigrationFailures",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;
  const auto sourcePath = root_ / "MigrationFailures" / "Results" /
                          (source.value().resultId + ".bteresult");
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto sourceBytes = readBytes(sourcePath);
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok()) << retention.error().message;
  const std::vector<std::pair<bte::results::testing::FailurePoint, char>>
      failures{{bte::results::testing::FailurePoint::migrationCopy, '1'},
               {bte::results::testing::FailurePoint::migrationWrite, '2'},
               {bte::results::testing::FailurePoint::migrationValidation, '3'},
               {bte::results::testing::FailurePoint::catalogVisibility, '4'}};

  for (const auto &[failure, identity] : failures) {
    const auto candidateId = std::string(32, identity);
    bte::results::testing::forceNextResultId(candidateId);
    bte::results::testing::failNext(failure);

    const auto migrated =
        store.value()->migrateSchema2Copy(source.value().resultId);

    EXPECT_FALSE(migrated.ok());
    EXPECT_EQ(readBytes(sourcePath), sourceBytes);
    EXPECT_TRUE(store.value()->openResult(source.value().resultId).ok());
    EXPECT_TRUE(
        std::filesystem::is_empty(root_ / "MigrationFailures" / "Staging"));
    const auto references = retention.value()->references(candidateId);
    ASSERT_TRUE(references.ok()) << references.error().message;
    EXPECT_TRUE(references.value().empty());
    std::size_t resultArtifacts = 0;
    for (const auto &entry : std::filesystem::directory_iterator(
             root_ / "MigrationFailures" / "Results")) {
      if (entry.path().extension() == ".bteresult") {
        ++resultArtifacts;
      }
    }
    EXPECT_EQ(resultArtifacts, 1U);
  }
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationPreservesSourceWhenSegmentRetentionFails) {
  using bte::data::testing::RetentionFailurePoint;

  const auto directory = root_ / "MigrationRetentionFailure";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;

  for (const auto failure : {RetentionFailurePoint::databaseOpen,
                             RetentionFailurePoint::boundPreparation}) {
    bte::data::testing::failRetentionAfter(failure);
    const auto migrated =
        store.value()->migrateSchema2Copy(source.value().resultId);
    bte::data::testing::clearRetentionFailure();

    ASSERT_FALSE(migrated.ok()) << static_cast<int>(failure);
    EXPECT_EQ(migrated.error().code, bte::core::ErrorCode::internal);
    ASSERT_TRUE(store.value()->openResult(source.value().resultId).ok());
    EXPECT_TRUE(std::filesystem::is_empty(directory / "Staging"));
    std::size_t resultArtifacts = 0;
    for (const auto &entry :
         std::filesystem::directory_iterator(directory / "Results")) {
      if (entry.path().extension() == ".bteresult") {
        ++resultArtifacts;
      }
    }
    EXPECT_EQ(resultArtifacts, 1U);
  }
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationPropagatesEveryDatabaseFailureStage) {
  using bte::results::testing::FailurePoint;

  auto store = bte::results::ResultStore::open(root_ / "MigrationFaultMatrix",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;

  const std::vector<std::pair<FailurePoint, std::uint32_t>> failurePoints{
      {FailurePoint::databaseOpen, 64},
      {FailurePoint::sqlExecution, 64},
      {FailurePoint::statementPreparation, 64},
      {FailurePoint::textBinding, 64},
      {FailurePoint::integerBinding, 64},
      {FailurePoint::optionalIntegerBinding, 64},
      {FailurePoint::statementExecution, 64},
  };
  for (const auto &[point, maximumOccurrences] : failurePoints) {
    auto exhausted = false;
    for (std::uint32_t occurrence = 0; occurrence < maximumOccurrences;
         ++occurrence) {
      bte::results::testing::failAfter(point, occurrence);
      const auto migrated =
          store.value()->migrateSchema2Copy(source.value().resultId);
      const auto failurePending = bte::results::testing::failurePending();
      bte::results::testing::clearFailure();

      if (failurePending) {
        ASSERT_TRUE(migrated.ok()) << migrated.error().message;
        exhausted = true;
        break;
      }
      ASSERT_FALSE(migrated.ok())
          << "fault point " << static_cast<int>(point) << " at occurrence "
          << occurrence << " was consumed without failing migration";
      EXPECT_TRUE(store.value()->openResult(source.value().resultId).ok());
      EXPECT_TRUE(std::filesystem::is_empty(root_ / "MigrationFaultMatrix" /
                                            "Staging"));
    }
    ASSERT_TRUE(exhausted)
        << "fault point " << static_cast<int>(point)
        << " did not reach a successful migration within the probe range";
  }
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationSkipsOccupiedDestinationIdWithoutClobbering) {
  auto store = bte::results::ResultStore::open(root_ / "MigrationCollision",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto createLegacyResult = [&]() {
    auto writer = store.value()->begin(descriptor());
    if (!writer.ok()) {
      return bte::core::Result<bte::results::FinalizedResult>{writer.error()};
    }
    auto appended = writer.value()->append(records());
    if (!appended.ok()) {
      return bte::core::Result<bte::results::FinalizedResult>{appended.error()};
    }
    return writer.value()->finalizeAndPromote(bte::results::RunStatus::failed,
                                              {}, "legacy failure");
  };
  const auto source = createLegacyResult();
  ASSERT_TRUE(source.ok()) << source.error().message;
  const auto occupied = createLegacyResult();
  ASSERT_TRUE(occupied.ok()) << occupied.error().message;
  const auto occupiedPath = root_ / "MigrationCollision" / "Results" /
                            (occupied.value().resultId + ".bteresult");
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto occupiedBytes = readBytes(occupiedPath);
  bte::results::testing::forceNextResultId(occupied.value().resultId);

  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);

  ASSERT_TRUE(migrated.ok()) << migrated.error().message;
  EXPECT_NE(migrated.value().resultId, occupied.value().resultId);
  EXPECT_EQ(readBytes(occupiedPath), occupiedBytes);
  const auto preserved = store.value()->openResult(occupied.value().resultId);
  ASSERT_TRUE(preserved.ok()) << preserved.error().message;
  EXPECT_EQ(preserved.value().canonicalResultHash,
            occupied.value().canonicalResultHash);
}

TEST_F(ResultStoreFixture,
       importAndMigrationRetryWhenAllocatedIdentityHasLeaseFile) {
  const auto storeRoot = root_ / "LeaseIdentityCollision";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(source.ok()) << source.error().message;
  const auto sourcePath =
      storeRoot / "Results" / (source.value().resultId + ".bteresult");
  const auto occupiedId = std::string(32, 'a');
  const auto occupiedLease = storeRoot / "Leases" / (occupiedId + ".sqlite3");
  {
    std::ofstream lease{occupiedLease, std::ios::binary};
    ASSERT_TRUE(lease.is_open());
    lease << "preserve occupied lease identity";
    ASSERT_TRUE(lease.good());
  }
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto occupiedBytes = readBytes(occupiedLease);

  bte::results::testing::forceNextResultId(occupiedId);
  const auto imported = store.value()->importResult(sourcePath);
  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_NE(imported.value().resultId, occupiedId);
  EXPECT_EQ(readBytes(occupiedLease), occupiedBytes);

  bte::results::testing::forceNextResultId(occupiedId);
  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);
  ASSERT_TRUE(migrated.ok()) << migrated.error().message;
  EXPECT_NE(migrated.value().resultId, occupiedId);
  EXPECT_EQ(readBytes(occupiedLease), occupiedBytes);
  EXPECT_TRUE(store.value()->openResult(source.value().resultId).ok());
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationRejectsCorruptSourceWithoutCreatingCopy) {
  auto store = bte::results::ResultStore::open(root_ / "MigrationCorrupt",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;
  const auto sourcePath = root_ / "MigrationCorrupt" / "Results" /
                          (source.value().resultId + ".bteresult");
  executeSql(sourcePath, "UPDATE result_meta SET canonical_hash='" +
                             std::string(64, '0') + "'");
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto sourceBytes = readBytes(sourcePath);

  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);

  ASSERT_FALSE(migrated.ok());
  EXPECT_EQ(migrated.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_EQ(readBytes(sourcePath), sourceBytes);
  EXPECT_TRUE(
      std::filesystem::is_empty(root_ / "MigrationCorrupt" / "Staging"));
  EXPECT_TRUE(std::filesystem::is_empty(root_ / "MigrationCorrupt" / "Drafts"));
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationRejectsUnavailableDataReferenceWithoutChangingSource) {
  auto store = bte::results::ResultStore::open(root_ / "MigrationMissingData",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "legacy failure");
  ASSERT_TRUE(source.ok()) << source.error().message;
  const auto opened = store.value()->openResult(source.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  ASSERT_FALSE(opened.value().descriptor.dataSelection.spans.empty());
  const auto sourcePath = root_ / "MigrationMissingData" / "Results" /
                          (source.value().resultId + ".bteresult");
  const auto segmentPath =
      root_ / "Data" / "Segments" /
      (opened.value().descriptor.dataSelection.spans.front().segmentId +
       ".btedata");
  const auto readBytes = [](const std::filesystem::path &path) {
    std::ifstream input{path, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  };
  const auto sourceBytes = readBytes(sourcePath);
  ASSERT_TRUE(std::filesystem::remove(segmentPath));

  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);

  ASSERT_FALSE(migrated.ok());
  EXPECT_EQ(migrated.error().code,
            bte::core::ErrorCode::dataSnapshotUnavailable);
  EXPECT_EQ(readBytes(sourcePath), sourceBytes);
  EXPECT_TRUE(
      std::filesystem::is_empty(root_ / "MigrationMissingData" / "Staging"));
}

TEST_F(ResultStoreFixture,
       schemaTwoMigrationRejectsSchemaThreeAndInvalidResultIdentities) {
  const auto directory = root_ / "MigrationWrongSchema";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto schemaThree = createSchemaThreeResult(
      *store.value(), schemaThreeDescriptor(),
      bte::results::RunStatus::completed, "already schema three");
  ASSERT_TRUE(schemaThree.ok()) << schemaThree.error().message;

  const auto wrongSchema =
      store.value()->migrateSchema2Copy(schemaThree.value().resultId);
  ASSERT_FALSE(wrongSchema.ok());
  EXPECT_EQ(wrongSchema.error().code, bte::core::ErrorCode::schemaMismatch);
  const auto invalidId = store.value()->migrateSchema2Copy("invalid");
  ASSERT_FALSE(invalidId.ok());
  EXPECT_EQ(invalidId.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_TRUE(std::filesystem::is_empty(directory / "Staging"));
}

class ReproducibilitySystemCallFailure final {
public:
  explicit ReproducibilitySystemCallFailure(
      const bte::results::testing::ReproducibilitySystemCall systemCall,
      const std::uint32_t successfulCallsBeforeFailure = 0) {
    bte::results::testing::failNextReproducibilitySystemCall(
        systemCall, successfulCallsBeforeFailure, EIO);
  }

  ~ReproducibilitySystemCallFailure() {
    bte::results::testing::clearReproducibilitySystemCallFailure();
  }

  ReproducibilitySystemCallFailure(const ReproducibilitySystemCallFailure &) =
      delete;
  ReproducibilitySystemCallFailure &
  operator=(const ReproducibilitySystemCallFailure &) = delete;
};

TEST_F(ResultStoreFixture,
       reproducibilityEvidencePersistenceReportsAtomicSystemCallFailures) {
  using bte::results::testing::ReproducibilitySystemCall;
  struct ExpectedFailure final {
    ReproducibilitySystemCall systemCall;
    std::string_view message;
  };
  const std::array failures{
      ExpectedFailure{ReproducibilitySystemCall::openLock,
                      "Unable to open verification store lock"},
      ExpectedFailure{ReproducibilitySystemCall::lockExclusive,
                      "Unable to lock verification store"},
      ExpectedFailure{ReproducibilitySystemCall::openStagingFile,
                      "Unable to create verification staging file"},
      ExpectedFailure{ReproducibilitySystemCall::writeStagingFile,
                      "Unable to write verification staging file"},
      ExpectedFailure{ReproducibilitySystemCall::flushStagingFile,
                      "Unable to flush verification staging file"},
      ExpectedFailure{ReproducibilitySystemCall::closeStagingFile,
                      "Unable to close verification staging file"},
      ExpectedFailure{ReproducibilitySystemCall::installEvidence,
                      "Unable to install verification evidence"},
  };

  for (std::size_t index = 0; index < failures.size(); ++index) {
    const auto directory =
        root_ / ("VerificationSystemCall" + std::to_string(index));
    auto store = bte::results::VerificationStore::open(directory);
    ASSERT_TRUE(store.ok()) << store.error().message;

    const auto created = [&] {
      ReproducibilitySystemCallFailure inject{failures[index].systemCall};
      return store.value()->create(schemaThreeDescriptor());
    }();

    ASSERT_FALSE(created.ok());
    EXPECT_EQ(created.error().code, bte::core::ErrorCode::permissionDenied);
    EXPECT_NE(created.error().message.find(failures[index].message),
              std::string::npos);
    const auto listed = store.value()->list();
    ASSERT_TRUE(listed.ok()) << listed.error().message;
    EXPECT_TRUE(listed.value().empty());
    for (const auto &entry :
         std::filesystem::directory_iterator(directory / "Verifications")) {
      EXPECT_EQ(entry.path().filename().string().find(".tmp-"),
                std::string::npos);
    }
  }
}

TEST_F(ResultStoreFixture,
       reproducibilityVerificationCreateReportsLeaseOpenFailure) {
  using bte::results::testing::ReproducibilitySystemCall;
  const auto directory = root_ / "VerificationLeaseOpenFailure";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto created = [&] {
    ReproducibilitySystemCallFailure inject{ReproducibilitySystemCall::openLock,
                                            1};
    return store.value()->create(schemaThreeDescriptor());
  }();

  ASSERT_FALSE(created.ok());
  EXPECT_EQ(created.error().code, bte::core::ErrorCode::permissionDenied);
  EXPECT_NE(created.error().message.find("Unable to open verification lease"),
            std::string::npos);
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  EXPECT_TRUE(listed.value().empty());
}

TEST_F(ResultStoreFixture,
       reproducibilityEvidenceReplacementFailurePreservesPriorEvidence) {
  using bte::results::testing::ReproducibilitySystemCall;
  const auto directory = root_ / "VerificationReplaceFailure";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto created = store.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(created.ok()) << created.error().message;

  const auto updated = [&] {
    ReproducibilitySystemCallFailure inject{
        ReproducibilitySystemCall::replaceEvidence};
    return store.value()->beginAttempt(created.value().verificationId);
  }();

  ASSERT_FALSE(updated.ok());
  EXPECT_EQ(updated.error().code, bte::core::ErrorCode::permissionDenied);
  EXPECT_NE(
      updated.error().message.find("Unable to replace verification evidence"),
      std::string::npos);
  const auto reopened = store.value()->load(created.value().verificationId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value(), created.value());
  for (const auto &entry :
       std::filesystem::directory_iterator(directory / "Verifications")) {
    EXPECT_EQ(entry.path().filename().string().find(".tmp-"),
              std::string::npos);
  }
}

TEST_F(ResultStoreFixture,
       reproducibilityStoreRetriesAfterConfiguredSuccessfulLockOpen) {
  using bte::results::testing::ReproducibilitySystemCall;
  const auto directory = root_ / "VerificationLockRetry";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  std::string firstVerificationId;
  auto secondErrorCode = bte::core::ErrorCode::invalidArgument;
  std::string secondErrorMessage;
  {
    ReproducibilitySystemCallFailure inject{ReproducibilitySystemCall::openLock,
                                            2};
    const auto first = store.value()->create(schemaThreeDescriptor());
    ASSERT_TRUE(first.ok()) << first.error().message;
    firstVerificationId = first.value().verificationId;
    const auto second = store.value()->create(schemaThreeDescriptor());
    ASSERT_FALSE(second.ok());
    secondErrorCode = second.error().code;
    secondErrorMessage = second.error().message;
  }

  EXPECT_EQ(secondErrorCode, bte::core::ErrorCode::permissionDenied);
  EXPECT_NE(secondErrorMessage.find("Unable to open verification store lock"),
            std::string::npos);
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1U);
  EXPECT_EQ(listed.value().front().verificationId, firstVerificationId);
  EXPECT_TRUE(listed.value().front().evidence.has_value());
}

TEST_F(ResultStoreFixture, verificationMutationsRequireTheOwningStoreLease) {
  const auto directory = root_ / "VerificationForeignLease";
  const auto descriptor = schemaThreeDescriptor();
  auto owner = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(owner.ok()) << owner.error().message;
  const auto created = owner.value()->create(descriptor);
  ASSERT_TRUE(created.ok()) << created.error().message;

  auto observer = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(observer.ok()) << observer.error().message;
  const auto &verificationId = created.value().verificationId;
  const std::string resultId(32, 'a');
  const bte::results::FinalizedResult result{
      .resultId = resultId,
      .canonicalResultHash = std::string(64, 'b'),
  };

  EXPECT_FALSE(
      observer.value()->attachResultId("missing-verification", resultId).ok());
  EXPECT_FALSE(observer.value()->beginAttempt(verificationId).ok());

  const auto ownerAttempt = owner.value()->beginAttempt(verificationId);
  ASSERT_TRUE(ownerAttempt.ok()) << ownerAttempt.error().message;
  EXPECT_EQ(ownerAttempt.value().progressOrdinal, 1U);
  EXPECT_FALSE(observer.value()->attachResultId(verificationId, resultId).ok());
  const auto ownerAttached =
      owner.value()->attachResultId(verificationId, resultId);
  ASSERT_TRUE(ownerAttached.ok()) << ownerAttached.error().message;
  const auto beforeObserverMutations = owner.value()->load(verificationId);
  ASSERT_TRUE(beforeObserverMutations.ok())
      << beforeObserverMutations.error().message;
  EXPECT_FALSE(observer.value()
                   ->completeAttempt(verificationId, descriptor, result,
                                     bte::results::RunStatus::completed)
                   .ok());
  EXPECT_FALSE(observer.value()
                   ->failAttempt(verificationId, "fixtureFailure",
                                 "Observer does not own the lease")
                   .ok());
  EXPECT_FALSE(
      observer.value()
          ->cancelAttempt(verificationId, "Observer does not own the lease")
          .ok());
  const auto afterObserverMutations = owner.value()->load(verificationId);
  ASSERT_TRUE(afterObserverMutations.ok())
      << afterObserverMutations.error().message;
  EXPECT_EQ(afterObserverMutations.value(), beforeObserverMutations.value());

  const auto cancelDirectory = root_ / "VerificationForeignLeaseCancel";
  auto cancelOwner = bte::results::VerificationStore::open(cancelDirectory);
  ASSERT_TRUE(cancelOwner.ok()) << cancelOwner.error().message;
  const auto cancelCreated = cancelOwner.value()->create(descriptor);
  ASSERT_TRUE(cancelCreated.ok()) << cancelCreated.error().message;
  auto cancelObserver = bte::results::VerificationStore::open(cancelDirectory);
  ASSERT_TRUE(cancelObserver.ok()) << cancelObserver.error().message;
  EXPECT_FALSE(cancelObserver.value()
                   ->cancel(cancelCreated.value().verificationId)
                   .ok());
  const auto cancelUnchanged =
      cancelOwner.value()->load(cancelCreated.value().verificationId);
  ASSERT_TRUE(cancelUnchanged.ok()) << cancelUnchanged.error().message;
  EXPECT_EQ(cancelUnchanged.value(), cancelCreated.value());
}

TEST_F(ResultStoreFixture,
       verificationOperationsFailClosedWhenStoreLockCannotOpen) {
  using bte::results::testing::ReproducibilitySystemCall;
  const auto directory = root_ / "VerificationLockOpenFailures";
  const auto descriptor = schemaThreeDescriptor();
  using Operation =
      std::function<bool(bte::results::VerificationStore &, const std::string &,
                         const bte::results::RunDescriptor &,
                         const bte::results::FinalizedResult &)>;
  struct OperationCase final {
    const char *name;
    bool needsActiveAttempt;
    bool needsResultId;
    Operation operation;
  };
  const std::array<OperationCase, 10> operations{
      OperationCase{"beginAttempt", false, false,
                    [&](auto &store, const auto &id, const auto &,
                        const auto &) { return store.beginAttempt(id).ok(); }},
      OperationCase{
          "attachResultId", true, false,
          [&](auto &store, const auto &id, const auto &, const auto &result) {
            return store.attachResultId(id, result.resultId).ok();
          }},
      OperationCase{"completeAttempt", true, true,
                    [&](auto &store, const auto &id,
                        const auto &attemptDescriptor, const auto &result) {
                      return store
                          .completeAttempt(id, attemptDescriptor, result,
                                           bte::results::RunStatus::completed)
                          .ok();
                    }},
      OperationCase{
          "failAttempt", true, false,
          [&](auto &store, const auto &id, const auto &, const auto &) {
            return store.failAttempt(id, "fixtureFailure", "Fixture failure")
                .ok();
          }},
      OperationCase{
          "cancelAttempt", true, false,
          [&](auto &store, const auto &id, const auto &, const auto &) {
            return store.cancelAttempt(id, "Fixture cancellation").ok();
          }},
      OperationCase{"cancel", false, false,
                    [&](auto &store, const auto &id, const auto &,
                        const auto &) { return store.cancel(id).ok(); }},
      OperationCase{"recoverInterrupted", false, false,
                    [&](auto &store, const auto &, const auto &, const auto &) {
                      return store.recoverInterrupted().ok();
                    }},
      OperationCase{
          "hasVerifiedEvidence", false, false,
          [&](auto &store, const auto &, const auto &input, const auto &) {
            return store.hasVerifiedEvidence(input).ok();
          }},
      OperationCase{"hasVerifiedResult", false, false,
                    [&](auto &store, const auto &, const auto &input,
                        const auto &result) {
                      return store.hasVerifiedResult(input, result).ok();
                    }},
      OperationCase{"list", false, false,
                    [&](auto &store, const auto &, const auto &, const auto &) {
                      return store.list().ok();
                    }},
  };

  for (const auto &operation : operations) {
    const auto operationDirectory = directory / operation.name;
    auto storeResult =
        bte::results::VerificationStore::open(operationDirectory);
    ASSERT_TRUE(storeResult.ok()) << storeResult.error().message;
    auto store = std::move(storeResult).value();
    const auto created = store->create(descriptor);
    ASSERT_TRUE(created.ok()) << created.error().message;
    const auto verificationId = created.value().verificationId;
    const auto resultId = std::string(32, 'a');
    const bte::results::FinalizedResult result{
        .resultId = resultId,
        .canonicalResultHash = std::string(64, 'b'),
    };
    if (operation.needsActiveAttempt) {
      const auto started = store->beginAttempt(verificationId);
      ASSERT_TRUE(started.ok())
          << operation.name << ": " << started.error().message;
    }
    if (operation.needsResultId) {
      const auto attached = store->attachResultId(verificationId, resultId);
      ASSERT_TRUE(attached.ok())
          << operation.name << ": " << attached.error().message;
    }
    const auto before = store->load(verificationId);
    ASSERT_TRUE(before.ok())
        << operation.name << ": " << before.error().message;

    const auto succeeded = [&] {
      ReproducibilitySystemCallFailure inject{
          ReproducibilitySystemCall::openLock};
      return operation.operation(*store, verificationId, descriptor, result);
    }();
    EXPECT_FALSE(succeeded) << operation.name;

    const auto after = store->load(verificationId);
    ASSERT_TRUE(after.ok()) << operation.name << ": " << after.error().message;
    EXPECT_EQ(after.value(), before.value()) << operation.name;
  }
}

TEST_F(
    ResultStoreFixture,
    reproducibilityEvidencePersistsCanonicalIdentityWithoutPublishingResults) {
  const auto directory = root_ / "VerificationStore";
  const auto descriptor = schemaThreeDescriptor();
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto created = store.value()->create(descriptor);

  ASSERT_TRUE(created.ok()) << created.error().message;
  EXPECT_EQ(created.value().status, bte::results::VerificationStatus::running);
  EXPECT_EQ(created.value().progressOrdinal, 0U);
  EXPECT_TRUE(created.value().attempts.empty());
  EXPECT_EQ(created.value().identity.sha256.size(), 64U);
  EXPECT_EQ(created.value().integrityHash.size(), 64U);
  const auto reopened = store.value()->load(created.value().verificationId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value(), created.value());
  EXPECT_TRUE(std::filesystem::is_regular_file(
      directory / "Verifications" /
      (created.value().verificationId + ".bteverify")));
  EXPECT_FALSE(std::filesystem::exists(directory / "Results"));
  const auto verified = store.value()->hasVerifiedEvidence(descriptor);
  ASSERT_TRUE(verified.ok()) << verified.error().message;
  EXPECT_FALSE(verified.value());

  auto oversized = descriptor;
  const nlohmann::json largeParameters{{"payload", std::string(63'000, 'x')}};
  auto canonicalParameters = bte::core::serializeCanonicalJson(largeParameters);
  ASSERT_TRUE(canonicalParameters.ok()) << canonicalParameters.error().message;
  ASSERT_LT(canonicalParameters.value().size(), 64U * 1024U);
  oversized.provenance.canonicalParametersJson = canonicalParameters.value();
  const auto tooLarge = store.value()->create(oversized);
  ASSERT_FALSE(tooLarge.ok());
  EXPECT_EQ(tooLarge.error().code, bte::core::ErrorCode::invalidArgument);
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  EXPECT_EQ(listed.value().size(), 1U);
}

TEST_F(ResultStoreFixture,
       reproducibilityStoreRejectsIncompleteFunctionalInputsBeforeWriting) {
  using bte::results::ProvenanceAvailabilityState;
  using bte::results::RunDescriptor;
  using DescriptorMutation = std::function<void(RunDescriptor &)>;

  auto store = bte::results::VerificationStore::open(root_ / "InvalidInputs");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto valid = schemaThreeDescriptor();
  const std::vector<DescriptorMutation> invalidMutations{
      [](auto &value) { value.schemaVersion = 2; },
      [](auto &value) { value.universe.clear(); },
      [](auto &value) { value.range.end = value.range.start; },
      [](auto &value) { value.initialCapitalMicrodollars = 0; },
      [](auto &value) { value.strategyId.clear(); },
      [](auto &value) {
        value.provenance.strategyMode =
            bte::results::StrategyMode::selectableConditions;
      },
      [](auto &value) { value.universe.push_back("SYN"); },
      [](auto &value) { value.dataSelection.snapshotId = "invalid"; },
      [](auto &value) { value.dataSelection.calendarHash = "invalid"; },
      [](auto &value) { value.dataSelection.splitManifestHash = "invalid"; },
      [](auto &value) { value.dataSelection.timeframe.clear(); },
      [](auto &value) { value.dataSelection.profile.clear(); },
      [](auto &value) { value.provenance.engineBuild.reset(); },
      [](auto &value) { value.provenance.engineBuild = ""; },
      [](auto &value) { value.provenance.timeframe = "ohlcv-1d"; },
      [](auto &value) { value.provenance.costProfile.reset(); },
      [](auto &value) { value.provenance.costProfile = ""; },
      [](auto &value) {
        value.provenance.commissionRatePartsPerBillion.reset();
      },
      [](auto &value) { value.provenance.commissionRatePartsPerBillion = -1; },
      [](auto &value) { value.provenance.slippageRatePartsPerBillion.reset(); },
      [](auto &value) { value.provenance.slippageRatePartsPerBillion = -1; },
      [](auto &value) { value.provenance.seed.reset(); },
      [](auto &value) { value.provenance.seed = -1; },
      [](auto &value) { value.provenance.apiVersion.clear(); },
      [](auto &value) { value.provenance.templateVersion.clear(); },
      [](auto &value) { value.provenance.runtime.reset(); },
      [](auto &value) {
        value.provenance.runtime->canonicalManifestJson = "{";
        value.provenance.runtime->manifestHash =
            bte::core::sha256(value.provenance.runtime->canonicalManifestJson);
      },
      [](auto &value) {
        value.provenance.runtime->canonicalManifestJson = "[]";
        value.provenance.runtime->manifestHash =
            bte::core::sha256(value.provenance.runtime->canonicalManifestJson);
      },
      [](auto &value) {
        value.provenance.runtime->canonicalManifestJson += " ";
        value.provenance.runtime->manifestHash =
            bte::core::sha256(value.provenance.runtime->canonicalManifestJson);
      },
      [](auto &value) { value.provenance.runtime->profileId.clear(); },
      [](auto &value) { value.provenance.runtime->pythonVersion.clear(); },
      [](auto &value) { value.provenance.runtime->pythonAbi.clear(); },
      [](auto &value) {
        value.provenance.runtime->stockbtSourceHash = "invalid";
      },
      [](auto &value) { value.provenance.sourceUtf8.clear(); },
      [](auto &value) { value.provenance.sourceUtf8 = std::string(1, '\0'); },
      [](auto &value) { value.provenance.sourceUtf8 = "bad\rsource"; },
      [](auto &value) { value.provenance.sourceUtf8 = "\xef\xbb\xbfsource"; },
      [](auto &value) {
        value.provenance.sourceUtf8 = std::string(1024U * 1024U + 1U, 'x');
      },
      [](auto &value) { value.provenance.sourceHash = std::string(64, '0'); },
      [](auto &value) { value.strategyHash = std::string(64, '0'); },
      [](auto &value) { value.provenance.provenanceAvailability.clear(); },
      [](auto &value) {
        value.provenance.provenanceAvailability.begin()->second =
            static_cast<ProvenanceAvailabilityState>(99);
      },
      [](auto &value) { value.provenance.canonicalParametersJson = "{"; },
      [](auto &value) { value.provenance.canonicalParametersJson = "null"; },
      [](auto &value) {
        value.provenance.canonicalParametersJson =
            R"({"quantity":1,"fast_period":2,"slow_period":3})";
      },
      [](auto &value) {
        value.provenance.runtime->manifestHash = std::string(64, '0');
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().version = "mismatched";
      },
      [](auto &value) { value.provenance.runtime->packages.clear(); },
      [](auto &value) {
        value.provenance.runtime->packages.front().name.clear();
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().version.clear();
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().artifactHash = "invalid";
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().name =
            value.provenance.runtime->packages.back().name;
      },
      [](auto &value) { value.dataSelection.spans.clear(); },
      [](auto &value) {
        value.dataSelection.spans[1].segmentOrdinal =
            value.dataSelection.spans[0].segmentOrdinal;
      },
      [](auto &value) { value.dataSelection.spans[0].symbol = "OTHER"; },
      [](auto &value) { value.dataSelection.spans[0].segmentId = "invalid"; },
      [](auto &value) { value.dataSelection.spans[0].segmentHash = "invalid"; },
      [](auto &value) { value.dataSelection.spans[0].rowCount = 0; },
      [](auto &value) {
        value.dataSelection.spans[0].firstTimestamp =
            bte::core::time::parseIso8601("2024-01-02 00:00:00+00:00").value();
        value.dataSelection.spans[0].lastTimestamp =
            bte::core::time::parseIso8601("2024-01-01 23:00:00+00:00").value();
      },
  };

  for (const auto &mutate : invalidMutations) {
    auto invalid = valid;
    mutate(invalid);
    const auto rejected = store.value()->create(invalid);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  }

  using ManifestMutation = std::function<void(nlohmann::json &)>;
  const std::vector<ManifestMutation> invalidManifestMutations{
      [](auto &manifest) { manifest["profileId"] = "mismatched-profile"; },
      [](auto &manifest) { manifest["pythonVersion"] = "3.12"; },
      [](auto &manifest) { manifest["pythonAbi"] = "cp312"; },
      [](auto &manifest) {
        manifest["stockbtSourceSha256"] = std::string(64, '0');
      },
      [](auto &manifest) { manifest["components"] = "invalid"; },
      [](auto &manifest) { manifest["components"][0] = "not-an-object"; },
      [](auto &manifest) { manifest["components"][0]["name"] = 1; },
      [](auto &manifest) { manifest["components"][0]["version"] = 1; },
      [](auto &manifest) { manifest["components"][0]["artifactSha256"] = 1; },
      [](auto &manifest) {
        manifest["components"].push_back(manifest["components"][0]);
      },
  };
  for (const auto &mutate : invalidManifestMutations) {
    auto invalid = valid;
    auto &runtime = invalid.provenance.runtime.value();
    auto parsed = bte::core::parseCanonicalJson(runtime.canonicalManifestJson);
    ASSERT_TRUE(parsed.ok()) << parsed.error().message;
    auto manifest = std::move(parsed).value();
    mutate(manifest);
    const auto canonical = bte::core::serializeCanonicalJson(manifest);
    ASSERT_TRUE(canonical.ok()) << canonical.error().message;
    runtime.canonicalManifestJson = canonical.value();
    runtime.manifestHash = bte::core::sha256(canonical.value());
    const auto rejected = store.value()->create(invalid);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  }
  const auto entries = store.value()->list();
  ASSERT_TRUE(entries.ok()) << entries.error().message;
  EXPECT_TRUE(entries.value().empty());
}

TEST_F(ResultStoreFixture,
       reproducibilityCoordinatorRunsThreeFreshAttemptsSequentially) {
  using namespace bte;
  const auto directory = root_ / "VerificationCoordinator";
  const auto descriptor = schemaThreeDescriptor();
  auto resultStore = results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(resultStore.ok()) << resultStore.error().message;
  auto evidenceStore = results::VerificationStore::open(directory);
  ASSERT_TRUE(evidenceStore.ok()) << evidenceStore.error().message;
  results::ReproducibilityCoordinator coordinator{*evidenceStore.value()};

  auto activeAttempts = 0;
  auto maximumActiveAttempts = 0;
  auto launches = 0;
  const auto evidence = coordinator.verify(
      descriptor,
      [this, &resultStore, &activeAttempts, &maximumActiveAttempts,
       &launches](const results::RunDescriptor &attemptDescriptor,
                  const core::CancellationToken &,
                  const results::VerificationResultIdPublisher &publishId)
          -> core::Result<results::VerificationAttemptOutput> {
        ++activeAttempts;
        maximumActiveAttempts = std::max(maximumActiveAttempts, activeAttempts);
        const auto ordinal = ++launches;
        const auto attempt =
            createSchemaThreeDraft(*resultStore.value(), attemptDescriptor);
        if (!attempt.ok()) {
          --activeAttempts;
          return attempt.error();
        }
        const auto published = publishId(attempt.value().resultId);
        if (!published.ok()) {
          --activeAttempts;
          return published.error();
        }
        --activeAttempts;
        EXPECT_EQ(ordinal, launches);
        return results::VerificationAttemptOutput{
            .descriptor = attemptDescriptor,
            .result = attempt.value(),
            .status = results::RunStatus::completed,
        };
      });

  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  EXPECT_EQ(evidence.value().status, results::VerificationStatus::verified);
  EXPECT_EQ(evidence.value().attempts.size(), 3U);
  EXPECT_EQ(launches, 3);
  EXPECT_EQ(maximumActiveAttempts, 1);
  for (const auto &attempt : evidence.value().attempts) {
    EXPECT_TRUE(attempt.resultId.has_value());
    EXPECT_EQ(attempt.terminalStatus, results::RunStatus::completed);
    EXPECT_TRUE(attempt.canonicalResultHash.has_value());
  }
  EXPECT_TRUE(resultStore.value()->list().value().empty());
  EXPECT_EQ(resultStore.value()->listDrafts().value().size(), 3U);
}

TEST_F(ResultStoreFixture,
       reproducibilityCoordinatorStopsAfterFailureAndCancellation) {
  using namespace bte;
  const auto directory = root_ / "VerificationCoordinatorOutcomes";
  const auto descriptor = schemaThreeDescriptor();
  auto resultStore = results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(resultStore.ok()) << resultStore.error().message;
  auto evidenceStore = results::VerificationStore::open(directory);
  ASSERT_TRUE(evidenceStore.ok()) << evidenceStore.error().message;
  results::ReproducibilityCoordinator coordinator{*evidenceStore.value()};

  auto launches = 0;
  const auto failed = coordinator.verify(
      descriptor,
      [this, &resultStore,
       &launches](const results::RunDescriptor &attemptDescriptor,
                  const core::CancellationToken &,
                  const results::VerificationResultIdPublisher &publishId)
          -> core::Result<results::VerificationAttemptOutput> {
        ++launches;
        if (launches == 2) {
          return core::makeError(core::ErrorCode::workerStartFailed,
                                 "second worker failed to start");
        }
        const auto attempt =
            createSchemaThreeDraft(*resultStore.value(), attemptDescriptor);
        if (!attempt.ok()) {
          return attempt.error();
        }
        const auto published = publishId(attempt.value().resultId);
        if (!published.ok()) {
          return published.error();
        }
        return results::VerificationAttemptOutput{
            .descriptor = attemptDescriptor,
            .result = attempt.value(),
            .status = results::RunStatus::completed,
        };
      });
  ASSERT_TRUE(failed.ok()) << failed.error().message;
  EXPECT_EQ(failed.value().status, results::VerificationStatus::failed);
  EXPECT_EQ(failed.value().attempts.size(), 2U);
  EXPECT_EQ(launches, 2);
  EXPECT_EQ(failed.value().attempts.back().error->code,
            "attemptExecutionFailed");

  core::CancellationSource cancellation;
  launches = 0;
  const auto canceledBetween = coordinator.verify(
      descriptor,
      [this, &resultStore, &launches,
       &cancellation](const results::RunDescriptor &attemptDescriptor,
                      const core::CancellationToken &,
                      const results::VerificationResultIdPublisher &publishId)
          -> core::Result<results::VerificationAttemptOutput> {
        ++launches;
        const auto attempt =
            createSchemaThreeDraft(*resultStore.value(), attemptDescriptor);
        if (!attempt.ok()) {
          return attempt.error();
        }
        const auto published = publishId(attempt.value().resultId);
        if (!published.ok()) {
          return published.error();
        }
        cancellation.requestCancellation();
        return results::VerificationAttemptOutput{
            .descriptor = attemptDescriptor,
            .result = attempt.value(),
            .status = results::RunStatus::completed,
        };
      },
      cancellation.token());
  ASSERT_TRUE(canceledBetween.ok()) << canceledBetween.error().message;
  EXPECT_EQ(canceledBetween.value().status,
            results::VerificationStatus::canceled);
  EXPECT_EQ(canceledBetween.value().attempts.size(), 1U);
  EXPECT_EQ(launches, 1);

  core::CancellationSource duringAttempt;
  launches = 0;
  const auto canceledDuring = coordinator.verify(
      descriptor,
      [&launches, &duringAttempt](
          const results::RunDescriptor &, const core::CancellationToken &,
          const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        ++launches;
        duringAttempt.requestCancellation();
        return core::makeError(core::ErrorCode::cancelled,
                               "worker canceled before creating a Result");
      },
      duringAttempt.token());
  ASSERT_TRUE(canceledDuring.ok()) << canceledDuring.error().message;
  EXPECT_EQ(canceledDuring.value().status,
            results::VerificationStatus::canceled);
  EXPECT_EQ(canceledDuring.value().attempts.size(), 1U);
  EXPECT_EQ(canceledDuring.value().attempts.front().error->code, "canceled");
  EXPECT_EQ(launches, 1);
}

TEST_F(ResultStoreFixture,
       reproducibilityCoordinatorContainsRunnerAndObserverFailures) {
  using namespace bte;
  const auto directory = root_ / "VerificationCoordinatorFailures";
  const auto descriptor = schemaThreeDescriptor();
  auto evidenceStore = results::VerificationStore::open(directory);
  ASSERT_TRUE(evidenceStore.ok()) << evidenceStore.error().message;
  results::ReproducibilityCoordinator coordinator{*evidenceStore.value()};

  const auto missingRunner = coordinator.verify(descriptor, {});
  ASSERT_FALSE(missingRunner.ok());
  EXPECT_EQ(missingRunner.error().code, core::ErrorCode::invalidArgument);

  auto nestedError = std::optional<core::ErrorCode>{};
  const auto nested = coordinator.verify(
      descriptor,
      [&coordinator,
       &nestedError](const results::RunDescriptor &attemptDescriptor,
                     const core::CancellationToken &,
                     const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        auto competingVerification =
            std::async(std::launch::async, [&coordinator, &attemptDescriptor,
                                            &nestedError] {
              const auto inner = coordinator.verify(
                  attemptDescriptor,
                  [](const results::RunDescriptor &,
                     const core::CancellationToken &,
                     const results::VerificationResultIdPublisher &)
                      -> core::Result<results::VerificationAttemptOutput> {
                    return core::makeError(
                        core::ErrorCode::internal,
                        "The competing runner must not execute");
                  });
              if (!inner.ok()) {
                nestedError = inner.error().code;
              }
            });
        competingVerification.get();
        return core::makeError(core::ErrorCode::workerStartFailed,
                               "The outer verification stopped");
      });
  ASSERT_TRUE(nested.ok()) << nested.error().message;
  EXPECT_EQ(nested.value().status, results::VerificationStatus::failed);
  ASSERT_TRUE(nestedError.has_value());
  EXPECT_EQ(nestedError.value(), core::ErrorCode::resourceBusy);

  const auto standardException = coordinator.verify(
      descriptor,
      [](const results::RunDescriptor &, const core::CancellationToken &,
         const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        throw std::runtime_error("runner exception");
      },
      {}, [](const results::VerificationEvidence &) { throw 1; });
  ASSERT_TRUE(standardException.ok()) << standardException.error().message;
  EXPECT_EQ(standardException.value().status,
            results::VerificationStatus::failed);
  ASSERT_EQ(standardException.value().attempts.size(), 1U);
  EXPECT_NE(standardException.value().attempts.front().error->message.find(
                "runner exception"),
            std::string::npos);

  const auto unknownException = coordinator.verify(
      descriptor,
      [](const results::RunDescriptor &, const core::CancellationToken &,
         const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> { throw 7; });
  ASSERT_TRUE(unknownException.ok()) << unknownException.error().message;
  EXPECT_EQ(unknownException.value().status,
            results::VerificationStatus::failed);
  ASSERT_EQ(unknownException.value().attempts.size(), 1U);
  EXPECT_EQ(unknownException.value().attempts.front().error->message,
            "Verification attempt raised an unknown error");

  const auto publicationFailure = coordinator.verify(
      descriptor,
      [](const results::RunDescriptor &attemptDescriptor,
         const core::CancellationToken &,
         const results::VerificationResultIdPublisher &publishId)
          -> core::Result<results::VerificationAttemptOutput> {
        const auto invalidPublication = publishId(std::string(32, 'z'));
        EXPECT_FALSE(invalidPublication.ok());
        return results::VerificationAttemptOutput{
            .descriptor = attemptDescriptor,
            .result = {.resultId = std::string(32, '1'),
                       .canonicalResultHash = std::string(64, 'a')},
            .status = results::RunStatus::completed,
        };
      });
  ASSERT_TRUE(publicationFailure.ok()) << publicationFailure.error().message;
  EXPECT_EQ(publicationFailure.value().status,
            results::VerificationStatus::failed);
  ASSERT_EQ(publicationFailure.value().attempts.size(), 1U);
  EXPECT_EQ(publicationFailure.value().attempts.front().error->message,
            "Attempt Result ID is invalid");

  core::CancellationSource cancellation;
  cancellation.requestCancellation();
  auto launches = 0;
  const auto canceledBeforeStart = coordinator.verify(
      descriptor,
      [&launches](const results::RunDescriptor &,
                  const core::CancellationToken &,
                  const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        ++launches;
        return core::makeError(core::ErrorCode::internal,
                               "A canceled runner must not execute");
      },
      cancellation.token());
  ASSERT_TRUE(canceledBeforeStart.ok()) << canceledBeforeStart.error().message;
  EXPECT_EQ(canceledBeforeStart.value().status,
            results::VerificationStatus::canceled);
  EXPECT_TRUE(canceledBeforeStart.value().attempts.empty());
  EXPECT_EQ(launches, 0);

  const auto oversizedFailure = coordinator.verify(
      descriptor,
      [](const results::RunDescriptor &, const core::CancellationToken &,
         const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        return core::makeError(core::ErrorCode::internal,
                               std::string(2049, 'x'));
      });
  ASSERT_FALSE(oversizedFailure.ok());
  EXPECT_EQ(oversizedFailure.error().code, core::ErrorCode::invalidArgument);
}

TEST_F(ResultStoreFixture,
       reproducibilityCoordinatorPropagatesVerificationStoreFailures) {
  using namespace bte;

  const auto createDirectory = root_ / "VerificationCreateFailure";
  auto createStore = results::VerificationStore::open(createDirectory);
  ASSERT_TRUE(createStore.ok()) << createStore.error().message;
  results::ReproducibilityCoordinator createCoordinator{*createStore.value()};
  auto invalidDescriptor = schemaThreeDescriptor();
  invalidDescriptor.provenance.sourceHash = std::string(64, '0');
  auto createRunnerCalls = 0;
  const auto createFailure = createCoordinator.verify(
      invalidDescriptor,
      [&createRunnerCalls](const results::RunDescriptor &,
                           const core::CancellationToken &,
                           const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        ++createRunnerCalls;
        return core::makeError(core::ErrorCode::internal,
                               "The invalid descriptor must not run");
      });
  ASSERT_FALSE(createFailure.ok());
  EXPECT_EQ(createFailure.error().code, core::ErrorCode::invalidArgument);
  EXPECT_EQ(createRunnerCalls, 0);

  const auto beginDirectory = root_ / "VerificationBeginFailure";
  auto beginStore = results::VerificationStore::open(beginDirectory);
  ASSERT_TRUE(beginStore.ok()) << beginStore.error().message;
  results::ReproducibilityCoordinator beginCoordinator{*beginStore.value()};
  auto beginEvidenceRemoved = false;
  auto beginRunnerCalls = 0;
  const auto beginFailure = beginCoordinator.verify(
      schemaThreeDescriptor(),
      [&beginRunnerCalls](const results::RunDescriptor &,
                          const core::CancellationToken &,
                          const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        ++beginRunnerCalls;
        return core::makeError(core::ErrorCode::internal,
                               "The removed evidence must not run");
      },
      {},
      [&beginDirectory,
       &beginEvidenceRemoved](const results::VerificationEvidence &evidence) {
        if (evidence.attempts.empty()) {
          beginEvidenceRemoved =
              std::filesystem::remove(beginDirectory / "Verifications" /
                                      (evidence.verificationId + ".bteverify"));
        }
      });
  ASSERT_FALSE(beginFailure.ok());
  EXPECT_EQ(beginFailure.error().code, core::ErrorCode::notFound);
  EXPECT_TRUE(beginEvidenceRemoved);
  EXPECT_EQ(beginRunnerCalls, 0);

  const auto completeDirectory = root_ / "VerificationCompleteFailure";
  auto completeStore = results::VerificationStore::open(completeDirectory);
  ASSERT_TRUE(completeStore.ok()) << completeStore.error().message;
  results::ReproducibilityCoordinator completeCoordinator{
      *completeStore.value()};
  std::string completeVerificationId;
  auto completeEvidenceCorrupted = false;
  const auto completeFailure = completeCoordinator.verify(
      schemaThreeDescriptor(),
      [&completeDirectory, &completeVerificationId, &completeEvidenceCorrupted](
          const results::RunDescriptor &attemptDescriptor,
          const core::CancellationToken &,
          const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        const auto evidencePath = completeDirectory / "Verifications" /
                                  (completeVerificationId + ".bteverify");
        std::ofstream output{evidencePath, std::ios::binary | std::ios::trunc};
        output << "{";
        output.close();
        completeEvidenceCorrupted = output.good();
        return results::VerificationAttemptOutput{
            .descriptor = attemptDescriptor,
            .result = {.resultId = std::string(32, '1'),
                       .canonicalResultHash = std::string(64, 'a')},
            .status = results::RunStatus::completed,
        };
      },
      {},
      [&completeVerificationId](const results::VerificationEvidence &evidence) {
        if (evidence.attempts.empty()) {
          completeVerificationId = evidence.verificationId;
        }
      });
  ASSERT_FALSE(completeFailure.ok());
  EXPECT_TRUE(completeEvidenceCorrupted);
  EXPECT_EQ(completeFailure.error().code, core::ErrorCode::schemaMismatch);

  const auto cancelDirectory = root_ / "VerificationCancelFailure";
  auto cancelStore = results::VerificationStore::open(cancelDirectory);
  ASSERT_TRUE(cancelStore.ok()) << cancelStore.error().message;
  results::ReproducibilityCoordinator cancelCoordinator{*cancelStore.value()};
  core::CancellationSource cancellation;
  auto cancelEvidenceRemoved = false;
  auto cancelRunnerCalls = 0;
  const auto cancelFailure = cancelCoordinator.verify(
      schemaThreeDescriptor(),
      [&cancelRunnerCalls](const results::RunDescriptor &,
                           const core::CancellationToken &,
                           const results::VerificationResultIdPublisher &)
          -> core::Result<results::VerificationAttemptOutput> {
        ++cancelRunnerCalls;
        return core::makeError(core::ErrorCode::internal,
                               "A canceled run must not start");
      },
      cancellation.token(),
      [&cancelDirectory, &cancelEvidenceRemoved,
       &cancellation](const results::VerificationEvidence &evidence) {
        if (evidence.attempts.empty()) {
          cancelEvidenceRemoved =
              std::filesystem::remove(cancelDirectory / "Verifications" /
                                      (evidence.verificationId + ".bteverify"));
          cancellation.requestCancellation();
        }
      });
  ASSERT_FALSE(cancelFailure.ok());
  EXPECT_EQ(cancelFailure.error().code, core::ErrorCode::notFound);
  EXPECT_TRUE(cancelEvidenceRemoved);
  EXPECT_EQ(cancelRunnerCalls, 0);
}

TEST_F(ResultStoreFixture,
       reproducibilityVerificationRequiresThreeIdenticalCompletedResults) {
  const auto directory = root_ / "VerificationMatching";
  const auto value = schemaThreeDescriptor();
  auto results = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(results.ok()) << results.error().message;
  auto verifications = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(verifications.ok()) << verifications.error().message;
  auto created = verifications.value()->create(value);
  ASSERT_TRUE(created.ok()) << created.error().message;

  for (std::size_t index = 0; index < 3; ++index) {
    const auto attemptResult = createSchemaThreeResult(
        *results.value(), value, bte::results::RunStatus::completed,
        "same functional result");
    ASSERT_TRUE(attemptResult.ok()) << attemptResult.error().message;
    auto started =
        verifications.value()->beginAttempt(created.value().verificationId);
    ASSERT_TRUE(started.ok()) << started.error().message;
    EXPECT_EQ(started.value().progressOrdinal, index + 1);
    auto attached = verifications.value()->attachResultId(
        created.value().verificationId, attemptResult.value().resultId);
    ASSERT_TRUE(attached.ok()) << attached.error().message;
    auto completed = verifications.value()->completeAttempt(
        created.value().verificationId, attemptResult.value().descriptor,
        asFinalized(attemptResult.value()), attemptResult.value().status);
    ASSERT_TRUE(completed.ok()) << completed.error().message;
    created = std::move(completed);
    if (index < 2) {
      EXPECT_EQ(created.value().status,
                bte::results::VerificationStatus::running);
    }
  }
  EXPECT_EQ(created.value().status, bte::results::VerificationStatus::verified);
  EXPECT_EQ(created.value().attempts.size(), 3U);
  const auto matches = verifications.value()->hasVerifiedEvidence(value);
  ASSERT_TRUE(matches.ok()) << matches.error().message;
  EXPECT_TRUE(matches.value());

  const auto verifiedResult = bte::results::FinalizedResult{
      .resultId = created.value().attempts.front().resultId.value(),
      .canonicalResultHash =
          created.value().attempts.front().canonicalResultHash.value(),
  };
  const auto resultMatches =
      verifications.value()->hasVerifiedResult(value, verifiedResult);
  ASSERT_TRUE(resultMatches.ok()) << resultMatches.error().message;
  EXPECT_TRUE(resultMatches.value());

  auto differentResult = verifiedResult;
  differentResult.canonicalResultHash = std::string(64, '0');
  const auto differentHash =
      verifications.value()->hasVerifiedResult(value, differentResult);
  ASSERT_TRUE(differentHash.ok()) << differentHash.error().message;
  EXPECT_FALSE(differentHash.value());
  differentResult.resultId = std::string(32, 'z');
  const auto invalidResultId =
      verifications.value()->hasVerifiedResult(value, differentResult);
  ASSERT_FALSE(invalidResultId.ok());
  EXPECT_EQ(invalidResultId.error().code,
            bte::core::ErrorCode::invalidArgument);

  auto changedSource = value;
  changedSource.provenance.sourceUtf8 += "# changed input\n";
  changedSource.provenance.sourceHash =
      bte::core::sha256(changedSource.provenance.sourceUtf8);
  changedSource.strategyHash = changedSource.provenance.sourceHash;
  auto sourceMismatch =
      verifications.value()->hasVerifiedEvidence(changedSource);
  ASSERT_TRUE(sourceMismatch.ok()) << sourceMismatch.error().message;
  EXPECT_FALSE(sourceMismatch.value());

  auto changedParameters = value;
  changedParameters.provenance.canonicalParametersJson =
      R"({"fast_period":2,"quantity":2,"slow_period":3})";
  auto parameterMismatch =
      verifications.value()->hasVerifiedEvidence(changedParameters);
  ASSERT_TRUE(parameterMismatch.ok()) << parameterMismatch.error().message;
  EXPECT_FALSE(parameterMismatch.value());

  auto changedSeed = value;
  changedSeed.provenance.seed = 1;
  auto seedMismatch = verifications.value()->hasVerifiedEvidence(changedSeed);
  ASSERT_TRUE(seedMismatch.ok()) << seedMismatch.error().message;
  EXPECT_FALSE(seedMismatch.value());

  auto changedRuntime = value;
  auto manifest = bte::core::parseCanonicalJson(
      changedRuntime.provenance.runtime->canonicalManifestJson);
  ASSERT_TRUE(manifest.ok()) << manifest.error().message;
  auto manifestValue = std::move(manifest).value();
  manifestValue["profileId"] = "fixture-profile-v2";
  auto canonicalManifest = bte::core::serializeCanonicalJson(manifestValue);
  ASSERT_TRUE(canonicalManifest.ok()) << canonicalManifest.error().message;
  changedRuntime.provenance.runtime->profileId = "fixture-profile-v2";
  changedRuntime.provenance.runtime->canonicalManifestJson =
      canonicalManifest.value();
  changedRuntime.provenance.runtime->manifestHash =
      bte::core::sha256(canonicalManifest.value());
  auto runtimeMismatch =
      verifications.value()->hasVerifiedEvidence(changedRuntime);
  ASSERT_TRUE(runtimeMismatch.ok()) << runtimeMismatch.error().message;
  EXPECT_FALSE(runtimeMismatch.value());
}

TEST_F(ResultStoreFixture,
       reproducibilityVerificationStopsAtMismatchFailureAndCancellation) {
  const auto directory = root_ / "VerificationOutcomes";
  const auto value = schemaThreeDescriptor();
  auto results = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(results.ok()) << results.error().message;
  auto verifications = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(verifications.ok()) << verifications.error().message;

  auto mismatch = verifications.value()->create(value);
  ASSERT_TRUE(mismatch.ok()) << mismatch.error().message;
  const auto firstResult = createSchemaThreeResult(
      *results.value(), value, bte::results::RunStatus::completed, "first");
  ASSERT_TRUE(firstResult.ok()) << firstResult.error().message;
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(mismatch.value().verificationId)
                  .ok());
  ASSERT_TRUE(verifications.value()
                  ->completeAttempt(mismatch.value().verificationId,
                                    firstResult.value().descriptor,
                                    asFinalized(firstResult.value()),
                                    firstResult.value().status)
                  .ok());
  const auto differentResult = createSchemaThreeResult(
      *results.value(), value, bte::results::RunStatus::completed, "second");
  ASSERT_TRUE(differentResult.ok()) << differentResult.error().message;
  ASSERT_NE(firstResult.value().canonicalResultHash,
            differentResult.value().canonicalResultHash);
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(mismatch.value().verificationId)
                  .ok());
  const auto mismatched = verifications.value()->completeAttempt(
      mismatch.value().verificationId, differentResult.value().descriptor,
      asFinalized(differentResult.value()), differentResult.value().status);
  ASSERT_TRUE(mismatched.ok()) << mismatched.error().message;
  EXPECT_EQ(mismatched.value().status,
            bte::results::VerificationStatus::mismatch);
  EXPECT_FALSE(verifications.value()
                   ->beginAttempt(mismatch.value().verificationId)
                   .ok());

  auto failed = verifications.value()->create(value);
  ASSERT_TRUE(failed.ok()) << failed.error().message;
  ASSERT_TRUE(
      verifications.value()->beginAttempt(failed.value().verificationId).ok());
  const auto overlongError = verifications.value()->failAttempt(
      failed.value().verificationId, std::string(129, 'e'), "too long");
  ASSERT_FALSE(overlongError.ok());
  EXPECT_EQ(overlongError.error().code, bte::core::ErrorCode::invalidArgument);
  const auto stillRunning =
      verifications.value()->load(failed.value().verificationId);
  ASSERT_TRUE(stillRunning.ok()) << stillRunning.error().message;
  EXPECT_EQ(stillRunning.value().status,
            bte::results::VerificationStatus::running);
  ASSERT_EQ(stillRunning.value().attempts.size(), 1U);
  EXPECT_FALSE(stillRunning.value().attempts.front().error.has_value());
  const auto failedAttempt = verifications.value()->failAttempt(
      failed.value().verificationId, "workerStartFailed",
      "Managed Python worker could not start");
  ASSERT_TRUE(failedAttempt.ok()) << failedAttempt.error().message;
  EXPECT_EQ(failedAttempt.value().status,
            bte::results::VerificationStatus::failed);
  ASSERT_EQ(failedAttempt.value().attempts.size(), 1U);
  EXPECT_EQ(failedAttempt.value().attempts.front().error->code,
            "workerStartFailed");

  auto failedSecond = verifications.value()->create(value);
  ASSERT_TRUE(failedSecond.ok()) << failedSecond.error().message;
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(failedSecond.value().verificationId)
                  .ok());
  ASSERT_TRUE(verifications.value()
                  ->completeAttempt(failedSecond.value().verificationId,
                                    firstResult.value().descriptor,
                                    asFinalized(firstResult.value()),
                                    firstResult.value().status)
                  .ok());
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(failedSecond.value().verificationId)
                  .ok());
  const auto secondFailure = verifications.value()->failAttempt(
      failedSecond.value().verificationId, "strategyHookTimeout",
      "The second Strategy callback exceeded its deadline");
  ASSERT_TRUE(secondFailure.ok()) << secondFailure.error().message;
  EXPECT_EQ(secondFailure.value().status,
            bte::results::VerificationStatus::failed);
  EXPECT_EQ(secondFailure.value().attempts.size(), 2U);
  EXPECT_FALSE(verifications.value()
                   ->beginAttempt(failedSecond.value().verificationId)
                   .ok());

  auto canceledBetween = verifications.value()->create(value);
  ASSERT_TRUE(canceledBetween.ok()) << canceledBetween.error().message;
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(canceledBetween.value().verificationId)
                  .ok());
  ASSERT_TRUE(verifications.value()
                  ->completeAttempt(canceledBetween.value().verificationId,
                                    firstResult.value().descriptor,
                                    asFinalized(firstResult.value()),
                                    firstResult.value().status)
                  .ok());
  const auto canceled =
      verifications.value()->cancel(canceledBetween.value().verificationId);
  ASSERT_TRUE(canceled.ok()) << canceled.error().message;
  EXPECT_EQ(canceled.value().status,
            bte::results::VerificationStatus::canceled);
  EXPECT_FALSE(verifications.value()
                   ->beginAttempt(canceledBetween.value().verificationId)
                   .ok());

  auto canceledDuring = verifications.value()->create(value);
  ASSERT_TRUE(canceledDuring.ok()) << canceledDuring.error().message;
  ASSERT_TRUE(verifications.value()
                  ->beginAttempt(canceledDuring.value().verificationId)
                  .ok());
  const auto canceledResult = createSchemaThreeResult(
      *results.value(), value, bte::results::RunStatus::canceled,
      "cancel requested");
  ASSERT_TRUE(canceledResult.ok()) << canceledResult.error().message;
  const auto canceledAttempt = verifications.value()->completeAttempt(
      canceledDuring.value().verificationId, canceledResult.value().descriptor,
      asFinalized(canceledResult.value()), canceledResult.value().status);
  ASSERT_TRUE(canceledAttempt.ok()) << canceledAttempt.error().message;
  EXPECT_EQ(canceledAttempt.value().status,
            bte::results::VerificationStatus::canceled);
  const auto reopenedCanceled =
      verifications.value()->load(canceledDuring.value().verificationId);
  ASSERT_TRUE(reopenedCanceled.ok()) << reopenedCanceled.error().message;
  EXPECT_EQ(reopenedCanceled.value().status,
            bte::results::VerificationStatus::canceled);
  ASSERT_EQ(reopenedCanceled.value().attempts.size(), 1U);
  EXPECT_EQ(reopenedCanceled.value().attempts.front().terminalStatus,
            bte::results::RunStatus::canceled);
}

TEST_F(ResultStoreFixture, verificationStoreRejectsSymlinkedLockFile) {
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
  const auto resultStoreRoot = root_ / "VerificationSymlinkLock";
  const auto directory = resultStoreRoot / "Verifications";
  std::filesystem::create_directories(directory);
  const auto target = root_ / "VerificationLockTarget";
  {
    std::ofstream contents{target};
    ASSERT_TRUE(contents.is_open());
    contents << "preserve target";
  }
  const auto lockPath = directory / ".verification-store.lock";
  std::filesystem::create_symlink(target, lockPath);

  const auto store = bte::results::VerificationStore::open(resultStoreRoot);
  ASSERT_FALSE(store.ok());
  EXPECT_EQ(store.error().code, bte::core::ErrorCode::permissionDenied);
  EXPECT_TRUE(std::filesystem::is_symlink(lockPath));
  std::ifstream preserved{target};
  ASSERT_TRUE(preserved.is_open());
  const auto preservedContents =
      std::string{std::istreambuf_iterator<char>{preserved},
                  std::istreambuf_iterator<char>{}};
  EXPECT_EQ(preservedContents, "preserve target");
#else
  GTEST_SKIP() << "Native no-follow verification locks require a supported OS.";
#endif
}

TEST_F(ResultStoreFixture, verificationStoreRejectsAFileAsItsRootDirectory) {
  const auto rootFile = root_ / "VerificationRootFile";
  {
    std::ofstream contents{rootFile, std::ios::binary};
    ASSERT_TRUE(contents.is_open());
    contents << "not a directory";
  }

  const auto store = bte::results::VerificationStore::open(rootFile);

  ASSERT_FALSE(store.ok());
  EXPECT_EQ(store.error().code, bte::core::ErrorCode::permissionDenied);
}

TEST_F(ResultStoreFixture,
       reproducibilityAttemptResultIdAssignmentsAreStableAndValidated) {
  const auto directory = root_ / "VerificationResultIdAssignment";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto evidence = store.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  ASSERT_TRUE(
      store.value()->beginAttempt(evidence.value().verificationId).ok());

  const auto invalidId =
      store.value()->attachResultId(evidence.value().verificationId, "invalid");
  ASSERT_FALSE(invalidId.ok());
  EXPECT_EQ(invalidId.error().code, bte::core::ErrorCode::invalidArgument);

  const auto assignedId = std::string(32, '1');
  const auto attached = store.value()->attachResultId(
      evidence.value().verificationId, assignedId);
  ASSERT_TRUE(attached.ok()) << attached.error().message;
  const auto sameId = store.value()->attachResultId(
      evidence.value().verificationId, assignedId);
  ASSERT_TRUE(sameId.ok()) << sameId.error().message;
  const auto conflictingId = store.value()->attachResultId(
      evidence.value().verificationId, std::string(32, '2'));
  ASSERT_FALSE(conflictingId.ok());
  EXPECT_EQ(conflictingId.error().code, bte::core::ErrorCode::invalidArgument);

  const auto persisted = store.value()->load(evidence.value().verificationId);
  ASSERT_TRUE(persisted.ok()) << persisted.error().message;
  ASSERT_EQ(persisted.value().attempts.size(), 1U);
  EXPECT_EQ(persisted.value().attempts.front().resultId, assignedId);
  EXPECT_FALSE(persisted.value().attempts.front().terminalStatus.has_value());
}

TEST_F(ResultStoreFixture,
       reproducibilityCompletionPersistsMismatchedAttemptResultIdentity) {
  const auto directory = root_ / "VerificationResultIdMismatch";
  const auto value = schemaThreeDescriptor();
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto evidence = store.value()->create(value);
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  ASSERT_TRUE(
      store.value()->beginAttempt(evidence.value().verificationId).ok());
  const auto assignedId = std::string(32, '1');
  ASSERT_TRUE(store.value()
                  ->attachResultId(evidence.value().verificationId, assignedId)
                  .ok());

  const auto mismatched = store.value()->completeAttempt(
      evidence.value().verificationId, value,
      {.resultId = std::string(32, '2'),
       .canonicalResultHash = std::string(64, 'a')},
      bte::results::RunStatus::completed);
  ASSERT_TRUE(mismatched.ok()) << mismatched.error().message;
  EXPECT_EQ(mismatched.value().status,
            bte::results::VerificationStatus::mismatch);
  ASSERT_EQ(mismatched.value().attempts.size(), 1U);
  EXPECT_EQ(mismatched.value().attempts.front().resultId, assignedId);
  EXPECT_EQ(mismatched.value().attempts.front().terminalStatus,
            bte::results::RunStatus::completed);
  ASSERT_TRUE(mismatched.value().attempts.front().error.has_value());
  EXPECT_EQ(mismatched.value().attempts.front().error->code,
            "attemptResultIdMismatch");

  const auto reopened = store.value()->load(evidence.value().verificationId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value().status,
            bte::results::VerificationStatus::mismatch);
  EXPECT_EQ(reopened.value().attempts.front().resultId, assignedId);
  ASSERT_TRUE(reopened.value().attempts.front().error.has_value());
  EXPECT_EQ(reopened.value().attempts.front().error->code,
            "attemptResultIdMismatch");
}

TEST_F(ResultStoreFixture,
       reproducibilityPersistsMaximumFailureDetailsAndIncompleteRunStatus) {
  const auto directory = root_ / "VerificationTerminalBoundaries";
  const auto value = schemaThreeDescriptor();
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  auto failed = store.value()->create(value);
  ASSERT_TRUE(failed.ok()) << failed.error().message;
  ASSERT_TRUE(store.value()->beginAttempt(failed.value().verificationId).ok());
  const auto maxDetails =
      store.value()->failAttempt(failed.value().verificationId,
                                 std::string(128, 'e'), std::string(2048, 'x'));
  ASSERT_TRUE(maxDetails.ok()) << maxDetails.error().message;
  const auto persistedFailure =
      store.value()->load(failed.value().verificationId);
  ASSERT_TRUE(persistedFailure.ok()) << persistedFailure.error().message;
  ASSERT_TRUE(persistedFailure.value().attempts.front().error.has_value());
  EXPECT_EQ(persistedFailure.value().attempts.front().error->code.size(), 128U);
  EXPECT_EQ(persistedFailure.value().attempts.front().error->message.size(),
            2048U);

  auto incomplete = store.value()->create(value);
  ASSERT_TRUE(incomplete.ok()) << incomplete.error().message;
  ASSERT_TRUE(
      store.value()->beginAttempt(incomplete.value().verificationId).ok());
  const auto incompleteResult = store.value()->completeAttempt(
      incomplete.value().verificationId, value,
      {.resultId = std::string(32, '3'),
       .canonicalResultHash = std::string(64, 'b')},
      bte::results::RunStatus::incomplete);
  ASSERT_TRUE(incompleteResult.ok()) << incompleteResult.error().message;
  EXPECT_EQ(incompleteResult.value().status,
            bte::results::VerificationStatus::failed);
  ASSERT_EQ(incompleteResult.value().attempts.size(), 1U);
  EXPECT_EQ(incompleteResult.value().attempts.front().terminalStatus,
            bte::results::RunStatus::incomplete);
  const auto reopenedIncomplete =
      store.value()->load(incomplete.value().verificationId);
  ASSERT_TRUE(reopenedIncomplete.ok()) << reopenedIncomplete.error().message;
  ASSERT_EQ(reopenedIncomplete.value().attempts.size(), 1U);
  EXPECT_EQ(reopenedIncomplete.value().attempts.front().terminalStatus,
            bte::results::RunStatus::incomplete);
}

TEST_F(ResultStoreFixture,
       reproducibilityCompletionPersistsFunctionalMismatchAndInterruption) {
  using bte::results::FinalizedResult;
  using bte::results::RunStatus;
  using bte::results::VerificationStatus;

  const auto directory = root_ / "VerificationCompletionMismatchAndInterrupt";
  const auto descriptor = schemaThreeDescriptor();
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  auto mismatchEvidence = store.value()->create(descriptor);
  ASSERT_TRUE(mismatchEvidence.ok()) << mismatchEvidence.error().message;
  const auto mismatchId = mismatchEvidence.value().verificationId;
  ASSERT_TRUE(store.value()->beginAttempt(mismatchId).ok());

  auto changedDescriptor = descriptor;
  changedDescriptor.provenance.sourceUtf8 += "# changed attempt input\n";
  changedDescriptor.provenance.sourceHash =
      bte::core::sha256(changedDescriptor.provenance.sourceUtf8);
  changedDescriptor.strategyHash = changedDescriptor.provenance.sourceHash;
  const FinalizedResult mismatchResult{
      .resultId = std::string(32, '4'),
      .canonicalResultHash = std::string(64, 'c'),
  };
  const auto mismatch = store.value()->completeAttempt(
      mismatchId, changedDescriptor, mismatchResult, RunStatus::completed);
  ASSERT_TRUE(mismatch.ok()) << mismatch.error().message;
  EXPECT_EQ(mismatch.value().status, VerificationStatus::mismatch);
  ASSERT_EQ(mismatch.value().attempts.size(), 1U);
  EXPECT_EQ(mismatch.value().attempts.front().terminalStatus,
            RunStatus::completed);
  EXPECT_EQ(mismatch.value().attempts.front().resultId,
            mismatchResult.resultId);
  ASSERT_TRUE(mismatch.value().attempts.front().error.has_value());
  EXPECT_EQ(mismatch.value().attempts.front().error->code,
            "functionalInputMismatch");
  const auto persistedMismatch = store.value()->load(mismatchId);
  ASSERT_TRUE(persistedMismatch.ok()) << persistedMismatch.error().message;
  EXPECT_EQ(persistedMismatch.value(), mismatch.value());

  auto interruptedEvidence = store.value()->create(descriptor);
  ASSERT_TRUE(interruptedEvidence.ok()) << interruptedEvidence.error().message;
  const auto interruptedId = interruptedEvidence.value().verificationId;
  ASSERT_TRUE(store.value()->beginAttempt(interruptedId).ok());
  const FinalizedResult interruptedResult{
      .resultId = std::string(32, '5'),
      .canonicalResultHash = std::string(64, 'd'),
  };
  const auto interrupted = store.value()->completeAttempt(
      interruptedId, descriptor, interruptedResult, RunStatus::interrupted);
  ASSERT_TRUE(interrupted.ok()) << interrupted.error().message;
  EXPECT_EQ(interrupted.value().status, VerificationStatus::interrupted);
  ASSERT_EQ(interrupted.value().attempts.size(), 1U);
  EXPECT_EQ(interrupted.value().attempts.front().terminalStatus,
            RunStatus::interrupted);
  EXPECT_EQ(interrupted.value().attempts.front().resultId,
            interruptedResult.resultId);
  EXPECT_EQ(interrupted.value().attempts.front().canonicalResultHash,
            interruptedResult.canonicalResultHash);
  const auto persistedInterruption = store.value()->load(interruptedId);
  ASSERT_TRUE(persistedInterruption.ok())
      << persistedInterruption.error().message;
  EXPECT_EQ(persistedInterruption.value(), interrupted.value());

  const auto unknownVerification = std::string(32, 'f');
  auto invalidResult = FinalizedResult{
      .resultId = "invalid",
      .canonicalResultHash = std::string(64, 'a'),
  };
  const auto invalidId = store.value()->completeAttempt(
      unknownVerification, descriptor, invalidResult, RunStatus::completed);
  ASSERT_FALSE(invalidId.ok());
  EXPECT_EQ(invalidId.error().code, bte::core::ErrorCode::invalidArgument);

  invalidResult.resultId = std::string(32, '6');
  invalidResult.canonicalResultHash = "invalid";
  const auto invalidHash = store.value()->completeAttempt(
      unknownVerification, descriptor, invalidResult, RunStatus::completed);
  ASSERT_FALSE(invalidHash.ok());
  EXPECT_EQ(invalidHash.error().code, bte::core::ErrorCode::invalidArgument);

  invalidResult.canonicalResultHash = std::string(64, 'a');
  const auto nonTerminal = store.value()->completeAttempt(
      unknownVerification, descriptor, invalidResult, RunStatus::running);
  ASSERT_FALSE(nonTerminal.ok());
  EXPECT_EQ(nonTerminal.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST_F(ResultStoreFixture,
       verificationStoreOpenRecoversAbandonedRunsAutomatically) {
  const auto directory = root_ / "VerificationAutomaticRecovery";
  const auto descriptor = schemaThreeDescriptor();
  auto abandonedStoreResult = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(abandonedStoreResult.ok())
      << abandonedStoreResult.error().message;
  auto abandonedStore = std::move(abandonedStoreResult).value();
  const auto created = abandonedStore->create(descriptor);
  ASSERT_TRUE(created.ok()) << created.error().message;
  const auto started =
      abandonedStore->beginAttempt(created.value().verificationId);
  ASSERT_TRUE(started.ok()) << started.error().message;
  abandonedStore.reset();

  auto reopened = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  const auto recovered = reopened.value()->load(created.value().verificationId);
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_EQ(recovered.value().status,
            bte::results::VerificationStatus::interrupted);
  ASSERT_EQ(recovered.value().attempts.size(), 1U);
  EXPECT_EQ(recovered.value().attempts.front().error->code,
            "applicationInterrupted");
}

TEST_F(ResultStoreFixture,
       verificationStoreOpenReportsLeaseFailureDuringRecovery) {
  using bte::results::testing::ReproducibilitySystemCall;
  const auto directory = root_ / "VerificationRecoveryLeaseFailure";
  const auto descriptor = schemaThreeDescriptor();
  auto abandonedStoreResult = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(abandonedStoreResult.ok())
      << abandonedStoreResult.error().message;
  auto abandonedStore = std::move(abandonedStoreResult).value();
  const auto created = abandonedStore->create(descriptor);
  ASSERT_TRUE(created.ok()) << created.error().message;
  ASSERT_TRUE(
      abandonedStore->beginAttempt(created.value().verificationId).ok());
  abandonedStore.reset();

  const auto failedOpen = [&] {
    ReproducibilitySystemCallFailure inject{ReproducibilitySystemCall::openLock,
                                            1};
    return bte::results::VerificationStore::open(directory);
  }();

  ASSERT_FALSE(failedOpen.ok());
  EXPECT_EQ(failedOpen.error().code, bte::core::ErrorCode::permissionDenied);
  EXPECT_NE(
      failedOpen.error().message.find("Unable to open verification lease"),
      std::string::npos);
  auto reopened = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  const auto recovered = reopened.value()->load(created.value().verificationId);
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_EQ(recovered.value().status,
            bte::results::VerificationStatus::interrupted);
}

TEST_F(ResultStoreFixture, verificationStoreOpenLeavesAnotherLiveRunAlone) {
  const auto directory = root_ / "VerificationLiveRun";
  auto activeStore = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(activeStore.ok()) << activeStore.error().message;
  const auto created = activeStore.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(created.ok()) << created.error().message;
  ASSERT_TRUE(
      activeStore.value()->beginAttempt(created.value().verificationId).ok());

  auto observer = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(observer.ok()) << observer.error().message;
  const auto stillActive =
      observer.value()->load(created.value().verificationId);
  ASSERT_TRUE(stillActive.ok()) << stillActive.error().message;
  EXPECT_EQ(stillActive.value().status,
            bte::results::VerificationStatus::running);
  EXPECT_TRUE(observer.value()->recoverInterrupted().value().empty());
}

TEST_F(
    ResultStoreFixture,
    reproducibilityVerificationRecoversInterruptedAndPreservesCorruptEvidence) {
  const auto directory = root_ / "VerificationRecovery";
  const auto value = schemaThreeDescriptor();
  auto results = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(results.ok()) << results.error().message;
  auto verificationsResult = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(verificationsResult.ok()) << verificationsResult.error().message;
  auto verifications = std::move(verificationsResult).value();
  auto evidence = verifications->create(value);
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  const auto attemptResult = createSchemaThreeResult(
      *results.value(), value, bte::results::RunStatus::completed, "attempt");
  ASSERT_TRUE(attemptResult.ok()) << attemptResult.error().message;
  ASSERT_TRUE(
      verifications->beginAttempt(evidence.value().verificationId).ok());
  EXPECT_FALSE(
      verifications->beginAttempt(evidence.value().verificationId).ok());
  ASSERT_TRUE(verifications
                  ->attachResultId(evidence.value().verificationId,
                                   attemptResult.value().resultId)
                  .ok());

  verifications.reset();
  auto reopened = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  const auto recovered =
      reopened.value()->load(evidence.value().verificationId);
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_EQ(recovered.value().status,
            bte::results::VerificationStatus::interrupted);
  ASSERT_EQ(recovered.value().attempts.size(), 1U);
  EXPECT_EQ(recovered.value().attempts.front().resultId,
            attemptResult.value().resultId);
  EXPECT_EQ(recovered.value().attempts.front().terminalStatus,
            bte::results::RunStatus::interrupted);
  EXPECT_FALSE(
      reopened.value()->beginAttempt(evidence.value().verificationId).ok());
  EXPECT_TRUE(reopened.value()->recoverInterrupted().value().empty());

  const auto evidencePath = directory / "Verifications" /
                            (evidence.value().verificationId + ".bteverify");
  std::ifstream input{evidencePath, std::ios::binary};
  const std::string originalBytes{std::istreambuf_iterator<char>{input},
                                  std::istreambuf_iterator<char>{}};
  input.close();
  const auto writeEvidenceBytes =
      [&evidencePath](const std::string_view bytes) {
        std::ofstream output{evidencePath, std::ios::binary | std::ios::trunc};
        if (!output.is_open()) {
          return false;
        }
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        output.close();
        return !output.fail();
      };

  const auto noncanonicalBytes = originalBytes + " ";
  ASSERT_TRUE(writeEvidenceBytes(noncanonicalBytes));
  const auto noncanonicalRead =
      reopened.value()->load(evidence.value().verificationId);
  ASSERT_FALSE(noncanonicalRead.ok());
  EXPECT_EQ(noncanonicalRead.error().code,
            bte::core::ErrorCode::schemaMismatch);

  auto originalDocument = bte::core::parseCanonicalJson(originalBytes);
  ASSERT_TRUE(originalDocument.ok()) << originalDocument.error().message;
  auto invalidIntegrity = std::move(originalDocument).value();
  invalidIntegrity["integrityHash"] = std::string(64, '0');
  const auto invalidIntegrityBytes =
      bte::core::serializeCanonicalJson(invalidIntegrity);
  ASSERT_TRUE(invalidIntegrityBytes.ok())
      << invalidIntegrityBytes.error().message;
  ASSERT_TRUE(writeEvidenceBytes(invalidIntegrityBytes.value()));
  const auto invalidIntegrityRead =
      reopened.value()->load(evidence.value().verificationId);
  ASSERT_FALSE(invalidIntegrityRead.ok());
  EXPECT_EQ(invalidIntegrityRead.error().code,
            bte::core::ErrorCode::schemaMismatch);
  ASSERT_TRUE(writeEvidenceBytes(originalBytes));

  auto corruptedBytes = originalBytes;
  ASSERT_FALSE(corruptedBytes.empty());
  corruptedBytes.back() = 'x';
  ASSERT_TRUE(writeEvidenceBytes(corruptedBytes));

  const auto corruptRead =
      reopened.value()->load(evidence.value().verificationId);
  ASSERT_FALSE(corruptRead.ok());
  EXPECT_EQ(corruptRead.error().code, bte::core::ErrorCode::schemaMismatch);
  std::ifstream preservedFile{evidencePath, std::ios::binary};
  const std::string preservedBytes{
      std::istreambuf_iterator<char>{preservedFile},
      std::istreambuf_iterator<char>{}};
  EXPECT_EQ(preservedBytes, corruptedBytes);
  const auto entries = reopened.value()->list();
  ASSERT_TRUE(entries.ok()) << entries.error().message;
  ASSERT_EQ(entries.value().size(), 1U);
  EXPECT_FALSE(entries.value().front().evidence.has_value());
  EXPECT_FALSE(entries.value().front().diagnostic.empty());
}

TEST_F(ResultStoreFixture,
       reproducibilityRecoveryPreservesAnAttemptWithoutPublishedResultId) {
  const auto directory = root_ / "VerificationRecoveryWithoutResult";
  auto storeResult = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(storeResult.ok()) << storeResult.error().message;
  auto store = std::move(storeResult).value();
  auto evidence = store->create(schemaThreeDescriptor());
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  const auto verificationId = evidence.value().verificationId;
  const auto started = store->beginAttempt(verificationId);
  ASSERT_TRUE(started.ok()) << started.error().message;
  ASSERT_FALSE(started.value().attempts.back().resultId.has_value());

  store.reset();
  auto reopened = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  const auto recovered = reopened.value()->load(verificationId);

  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_EQ(recovered.value().status,
            bte::results::VerificationStatus::interrupted);
  ASSERT_EQ(recovered.value().attempts.size(), 1U);
  const auto &attempt = recovered.value().attempts.front();
  EXPECT_FALSE(attempt.resultId.has_value());
  EXPECT_FALSE(attempt.terminalStatus.has_value());
  ASSERT_TRUE(attempt.error.has_value());
  EXPECT_EQ(attempt.error->code, "applicationInterrupted");

  const auto persisted = reopened.value()->load(verificationId);
  ASSERT_TRUE(persisted.ok()) << persisted.error().message;
  ASSERT_EQ(persisted.value().attempts.size(), 1U);
  EXPECT_FALSE(persisted.value().attempts.front().resultId.has_value());
  EXPECT_FALSE(persisted.value().attempts.front().terminalStatus.has_value());
  ASSERT_TRUE(persisted.value().attempts.front().error.has_value());
  EXPECT_EQ(persisted.value().attempts.front().error->code,
            "applicationInterrupted");
}

TEST_F(ResultStoreFixture,
       reproducibilityParserRejectsRehashedInvalidEvidenceStates) {
  using EvidenceMutation = std::function<void(nlohmann::json &)>;
  const auto directory = root_ / "VerificationInvalidEvidence";
  auto verifications = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(verifications.ok()) << verifications.error().message;
  const auto descriptor = schemaThreeDescriptor();
  const std::vector<EvidenceMutation> invalidMutations{
      [](auto &document) { document["schemaVersion"] = 2; },
      [](auto &document) { document["state"] = "unknown"; },
      [](auto &document) { document["state"] = 1; },
      [](auto &document) { document["progressOrdinal"] = 0; },
      [](auto &document) { document["progressOrdinal"] = 4; },
      [](auto &document) { document["verificationId"] = std::string(32, '1'); },
      [](auto &document) { document["identity"] = nlohmann::json::array(); },
      [](auto &document) { document["identityHash"] = std::string(64, '0'); },
      [](auto &document) { document["state"] = "verified"; },
      [](auto &document) {
        document["attempts"] = nlohmann::json::array();
        document["progressOrdinal"] = 0;
        document["state"] = "verified";
      },
      [](auto &document) { document["attempts"][0]["attemptOrdinal"] = 2; },
      [](auto &document) {
        document["attempts"][0]["resultId"] = std::string(33, '1');
      },
      [](auto &document) {
        document["attempts"][0]["resultId"] = std::string(32, 'z');
      },
      [](auto &document) { document["attempts"][0]["resultId"] = 1; },
      [](auto &document) {
        document["attempts"][0]["canonicalResultHash"] = "invalid";
      },
      [](auto &document) {
        document["attempts"][0]["canonicalResultHash"] = std::string(65, 'a');
      },
      [](auto &document) {
        document["attempts"][0]["terminalStatus"] = "running";
      },
      [](auto &document) {
        document["attempts"][0]["terminalStatus"] = std::string(33, 'x');
      },
      [](auto &document) {
        document["attempts"][0]["error"] = {{"code", 1},
                                            {"message", "failure"}};
      },
      [](auto &document) {
        document["attempts"][0]["error"] = {{"code", "only one field"}};
      },
      [](auto &document) {
        document["attempts"][0]["resultId"] = std::string(32, '1');
        document["attempts"][0]["terminalStatus"] = "completed";
      },
      [](auto &document) {
        document["attempts"][0]["terminalStatus"] = "failed";
      },
      [](auto &document) {
        document["attempts"][0]["error"] = {{"code", ""},
                                            {"message", "failure"}};
      },
      [](auto &document) {
        document["attempts"][0]["error"] = {
            {"code", "workerFailed"}, {"message", std::string(2049, 'x')}};
      },
      [](auto &document) {
        document["attempts"][0]["error"] = {
            {"code", "stillRunning"}, {"message", "attempt has not ended"}};
      },
      [](auto &document) {
        document["attempts"][0]["resultId"] = std::string(32, '1');
        document["attempts"][0]["terminalStatus"] = "failed";
      },
      [](auto &document) {
        document["attempts"].push_back(document["attempts"][0]);
        document["attempts"][0]["attemptOrdinal"] = 1;
        document["attempts"][1]["attemptOrdinal"] = 2;
        document["progressOrdinal"] = 2;
      },
  };

  for (const auto &mutate : invalidMutations) {
    const auto created = verifications.value()->create(descriptor);
    ASSERT_TRUE(created.ok()) << created.error().message;
    const auto started =
        verifications.value()->beginAttempt(created.value().verificationId);
    ASSERT_TRUE(started.ok()) << started.error().message;
    const auto evidencePath = directory / "Verifications" /
                              (created.value().verificationId + ".bteverify");
    ASSERT_TRUE(rewriteVerificationEvidence(evidencePath, mutate));

    const auto rejected =
        verifications.value()->load(created.value().verificationId);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::schemaMismatch);
  }
  const auto listed = verifications.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  EXPECT_EQ(listed.value().size(), invalidMutations.size());
  EXPECT_TRUE(std::ranges::all_of(listed.value(), [](const auto &entry) {
    return !entry.evidence.has_value() && !entry.diagnostic.empty();
  }));
}

TEST_F(ResultStoreFixture,
       reproducibilityRecoveryBeforeFirstAttemptDoesNotInventProgress) {
  const auto directory = root_ / "VerificationRecoveryBeforeAttempt";
  auto storeResult = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(storeResult.ok()) << storeResult.error().message;
  auto store = std::move(storeResult).value();
  const auto descriptor = schemaThreeDescriptor();
  const auto created = store->create(descriptor);
  ASSERT_TRUE(created.ok()) << created.error().message;
  ASSERT_TRUE(created.value().attempts.empty());
  EXPECT_EQ(created.value().progressOrdinal, 0U);

  const auto result = bte::results::FinalizedResult{
      .resultId = std::string(32, '1'),
      .canonicalResultHash = std::string(64, 'a'),
  };
  const auto noResultAssignment =
      store->attachResultId(created.value().verificationId, result.resultId);
  ASSERT_FALSE(noResultAssignment.ok());
  EXPECT_EQ(noResultAssignment.error().code,
            bte::core::ErrorCode::invalidArgument);
  const auto noCompletion =
      store->completeAttempt(created.value().verificationId, descriptor, result,
                             bte::results::RunStatus::completed);
  ASSERT_FALSE(noCompletion.ok());
  EXPECT_EQ(noCompletion.error().code, bte::core::ErrorCode::invalidArgument);
  const auto noFailure = store->failAttempt(created.value().verificationId,
                                            "workerFailed", "worker failed");
  ASSERT_FALSE(noFailure.ok());
  EXPECT_EQ(noFailure.error().code, bte::core::ErrorCode::invalidArgument);
  const auto noAttemptCancellation = store->cancelAttempt(
      created.value().verificationId, "cancellation requested");
  ASSERT_FALSE(noAttemptCancellation.ok());
  EXPECT_EQ(noAttemptCancellation.error().code,
            bte::core::ErrorCode::invalidArgument);
  const auto stillRunning = store->load(created.value().verificationId);
  ASSERT_TRUE(stillRunning.ok()) << stillRunning.error().message;
  EXPECT_EQ(stillRunning.value(), created.value());

  store.reset();
  auto reopened = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  const auto recovered = reopened.value()->load(created.value().verificationId);
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_EQ(recovered.value().verificationId, created.value().verificationId);
  EXPECT_EQ(recovered.value().status,
            bte::results::VerificationStatus::interrupted);
  EXPECT_EQ(recovered.value().progressOrdinal, 0U);
  EXPECT_TRUE(recovered.value().attempts.empty());

  const auto persisted = reopened.value()->load(created.value().verificationId);
  ASSERT_TRUE(persisted.ok()) << persisted.error().message;
  EXPECT_EQ(persisted.value(), recovered.value());
  const auto repeatedRecovery = reopened.value()->recoverInterrupted();
  ASSERT_TRUE(repeatedRecovery.ok()) << repeatedRecovery.error().message;
  EXPECT_TRUE(repeatedRecovery.value().empty());
}

TEST_F(ResultStoreFixture,
       reproducibilityParserRejectsRehashedVerifiedEvidenceWithDifferentRuns) {
  using bte::results::RunStatus;
  using bte::results::VerificationStatus;

  const auto directory = root_ / "VerificationMismatchedVerifiedEvidence";
  const auto descriptor = schemaThreeDescriptor();
  auto results = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(results.ok()) << results.error().message;
  auto verifications = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(verifications.ok()) << verifications.error().message;
  auto evidence = verifications.value()->create(descriptor);
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;

  for (std::size_t ordinal = 0; ordinal < 3; ++ordinal) {
    const auto result = createSchemaThreeResult(
        *results.value(), descriptor, RunStatus::completed, "same output");
    ASSERT_TRUE(result.ok()) << result.error().message;
    const auto started =
        verifications.value()->beginAttempt(evidence.value().verificationId);
    ASSERT_TRUE(started.ok()) << started.error().message;
    const auto completed = verifications.value()->completeAttempt(
        evidence.value().verificationId, result.value().descriptor,
        asFinalized(result.value()), result.value().status);
    ASSERT_TRUE(completed.ok()) << completed.error().message;
    evidence = completed;
  }
  ASSERT_EQ(evidence.value().status, VerificationStatus::verified);
  ASSERT_EQ(evidence.value().attempts.size(), 3U);
  EXPECT_EQ(evidence.value().attempts[0].canonicalResultHash,
            evidence.value().attempts[1].canonicalResultHash);
  EXPECT_EQ(evidence.value().attempts[1].canonicalResultHash,
            evidence.value().attempts[2].canonicalResultHash);

  const auto evidencePath = directory / "Verifications" /
                            (evidence.value().verificationId + ".bteverify");
  ASSERT_TRUE(rewriteVerificationEvidence(evidencePath, [](auto &document) {
    document["attempts"][1]["canonicalResultHash"] = std::string(64, 'f');
  }));
  const auto corrupted =
      verifications.value()->load(evidence.value().verificationId);
  ASSERT_FALSE(corrupted.ok());
  EXPECT_EQ(corrupted.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_TRUE(std::filesystem::is_regular_file(evidencePath));

  const auto matchingEvidence =
      verifications.value()->hasVerifiedEvidence(descriptor);
  ASSERT_TRUE(matchingEvidence.ok()) << matchingEvidence.error().message;
  EXPECT_FALSE(matchingEvidence.value());
}

TEST_F(ResultStoreFixture,
       reproducibilityCancelAttemptEnforcesMessageLengthBoundary) {
  using bte::results::VerificationStatus;

  auto store = bte::results::VerificationStore::open(
      root_ / "VerificationCancellationMessageBoundary");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto created = store.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(created.ok()) << created.error().message;
  ASSERT_TRUE(store.value()->beginAttempt(created.value().verificationId).ok());

  const auto rejected = store.value()->cancelAttempt(
      created.value().verificationId, std::string(2049, 'x'));
  ASSERT_FALSE(rejected.ok());
  EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  const auto stillRunning = store.value()->load(created.value().verificationId);
  ASSERT_TRUE(stillRunning.ok()) << stillRunning.error().message;
  EXPECT_EQ(stillRunning.value().status, VerificationStatus::running);
  ASSERT_EQ(stillRunning.value().attempts.size(), 1U);
  EXPECT_FALSE(stillRunning.value().attempts.front().error.has_value());

  const auto accepted = store.value()->cancelAttempt(
      created.value().verificationId, std::string(2048, 'c'));
  ASSERT_TRUE(accepted.ok()) << accepted.error().message;
  EXPECT_EQ(accepted.value().status, VerificationStatus::canceled);
  ASSERT_EQ(accepted.value().attempts.size(), 1U);
  ASSERT_TRUE(accepted.value().attempts.front().error.has_value());
  EXPECT_EQ(accepted.value().attempts.front().error->message.size(), 2048U);
}

TEST_F(ResultStoreFixture,
       draftActionsFailClosedForCorruptAndMissingArtifacts) {
  const auto directory = root_ / "DraftActionBoundaries";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto corruptDraft =
      createSchemaThreeDraft(*store.value(), descriptor());
  ASSERT_TRUE(corruptDraft.ok()) << corruptDraft.error().message;
  const auto corruptPath =
      directory / "Drafts" / (corruptDraft.value().resultId + ".bteresult");
  {
    std::ofstream corrupt{corruptPath, std::ios::binary | std::ios::trunc};
    ASSERT_TRUE(corrupt.is_open());
    corrupt << "damaged draft bytes";
    ASSERT_TRUE(corrupt.good());
  }
  const auto preservedBytes = [&] {
    std::ifstream input{corruptPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();

  const auto publication =
      store.value()->publishDraft(corruptDraft.value().resultId);
  ASSERT_FALSE(publication.ok());
  EXPECT_EQ(publication.error().code, bte::core::ErrorCode::schemaMismatch);
  const auto discard =
      store.value()->discardDraft(corruptDraft.value().resultId);
  ASSERT_FALSE(discard.ok());
  EXPECT_EQ(discard.error().code, bte::core::ErrorCode::schemaMismatch);
  const auto bytesAfterFailure = [&] {
    std::ifstream input{corruptPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();
  EXPECT_EQ(bytesAfterFailure, preservedBytes);
  EXPECT_FALSE(std::filesystem::exists(
      directory / "Results" / (corruptDraft.value().resultId + ".bteresult")));

  const auto discardable = createSchemaThreeDraft(*store.value(), descriptor());
  ASSERT_TRUE(discardable.ok()) << discardable.error().message;
  ASSERT_TRUE(store.value()->discardDraft(discardable.value().resultId).ok());
  const auto repeatedDiscard =
      store.value()->discardDraft(discardable.value().resultId);
  ASSERT_FALSE(repeatedDiscard.ok());
  EXPECT_EQ(repeatedDiscard.error().code, bte::core::ErrorCode::notFound);
  EXPECT_FALSE(std::filesystem::exists(
      directory / "Drafts" / (discardable.value().resultId + ".bteresult")));
}

TEST_F(ResultStoreFixture,
       purgeRejectsNonFileTrashArtifactWithoutReleasingReferences) {
  const auto directory = root_ / "NonFileTrashArtifact";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto resultId = finalized.value().resultId;
  ASSERT_TRUE(store.value()->moveToTrash(resultId).ok());

  const auto trashedPath = directory / "Trash" / (resultId + ".bteresult");
  ASSERT_TRUE(std::filesystem::remove(trashedPath));
  ASSERT_TRUE(std::filesystem::create_directory(trashedPath));
  const auto nonFile = store.value()->purge(resultId);
  ASSERT_FALSE(nonFile.ok());
  EXPECT_EQ(nonFile.error().code, bte::core::ErrorCode::internal);
  EXPECT_TRUE(std::filesystem::is_directory(trashedPath));

  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok()) << retention.error().message;
  const auto references = retention.value()->references(resultId);
  ASSERT_TRUE(references.ok()) << references.error().message;
  ASSERT_EQ(references.value().size(), 2U);

  ASSERT_TRUE(std::filesystem::remove(trashedPath));
  const auto missing = store.value()->purge(resultId);
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.error().code, bte::core::ErrorCode::notFound);
  const auto retainedAfterMissing = retention.value()->references(resultId);
  ASSERT_TRUE(retainedAfterMissing.ok())
      << retainedAfterMissing.error().message;
  EXPECT_EQ(retainedAfterMissing.value(), references.value());
}

TEST_F(ResultStoreFixture,
       schemaFourPersistsTypedTradingLedgerAndCanonicalHash) {
  const auto value = tradingDescriptor();
  auto store =
      bte::results::ResultStore::open(root_ / "SchemaFour", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const auto ledger = tradingRecords();
  const std::vector<bte::results::TradingRecord> checkpoint{ledger.front()};
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("checkpoint-0", checkpoint).ok());
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("checkpoint-0", checkpoint).ok());
  auto reusedRequest = checkpoint;
  std::get<bte::results::TradingPortfolioRecord>(reusedRequest.front().payload)
      .cashMicrodollars++;
  EXPECT_FALSE(
      writer.value()->appendTradingRecords("checkpoint-0", reusedRequest).ok());
  const auto rejectedGenericAppend = writer.value()->append(records());
  EXPECT_FALSE(rejectedGenericAppend.ok());
  const std::vector<bte::results::TradingRecord> terminal{ledger.back()};
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("terminal-1", terminal).ok());
  const auto summary = bte::results::FinalSummary{
      .finalEquityMicrodollars = 100'000'000,
      .pnlMicrodollars = 0,
  };
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed, summary, "User ended session");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  EXPECT_EQ(finalized.value().canonicalResultHash,
            "d1edacc00c2b1facb6fa0f5b30955ce396e20e7436bd93c00bfd9574a0e374d0");

  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().schemaVersion, 4);
  EXPECT_EQ(opened.value().descriptor, value);
  EXPECT_EQ(opened.value().trading, value.trading);
  EXPECT_EQ(opened.value().tradingRecords, ledger);
  EXPECT_TRUE(opened.value().capabilities.trades);
  EXPECT_EQ(opened.value().summary, summary);
}

TEST_F(ResultStoreFixture,
       schemaFourRequiresInitialCheckpointAndTerminalRecord) {
  auto store = bte::results::ResultStore::open(root_ / "SchemaFourRules",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto wrongSchema = tradingDescriptor();
  wrongSchema.trading.reset();
  auto wrongCapital = tradingDescriptor();
  ++wrongCapital.trading->initialCapitalMicrodollars;
  auto wrongStart = tradingDescriptor();
  wrongStart.trading->resolvedStartTimestamp = wrongStart.range.end;
  auto wrongStrategy = tradingDescriptor();
  wrongStrategy.strategyId = "another-strategy";
  auto wrongPolicy = tradingDescriptor();
  wrongPolicy.trading->numericPolicy = "unsupported";
  for (const auto &invalid :
       {wrongSchema, wrongCapital, wrongStart, wrongStrategy, wrongPolicy}) {
    const auto rejected = store.value()->begin(invalid);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  }
  auto writer = store.value()->begin(tradingDescriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const auto ledger = tradingRecords();
  auto wrongSequence = ledger.front();
  wrongSequence.sequence = 1;
  auto wrongBalance = ledger.front();
  std::get<bte::results::TradingPortfolioRecord>(wrongBalance.payload)
      .cashMicrodollars--;
  auto wrongPayload = ledger.back();
  wrongPayload.sequence = 0;
  for (const auto &invalid : {wrongSequence, wrongBalance, wrongPayload}) {
    const auto rejected =
        writer.value()->appendTradingRecords("checkpoint", {invalid});
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  }
  EXPECT_FALSE(
      writer.value()->appendTradingRecords("bad request", ledger).ok());
  ASSERT_TRUE(writer.value()
                  ->appendTradingRecords("checkpoint", {ledger.front()})
                  .ok());
  const auto missingTerminal = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
      "User ended session");
  EXPECT_FALSE(missingTerminal.ok());
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("terminal", {ledger.back()}).ok());
  auto afterTerminal = ledger.front();
  afterTerminal.sequence = 2;
  EXPECT_FALSE(writer.value()
                   ->appendTradingRecords("after-terminal", {afterTerminal})
                   .ok());
  const auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
      "User ended session");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto reopened =
      store.value()->openDraftWithData(finalized.value().resultId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value().result.tradingRecords, ledger);
}

TEST_F(ResultStoreFixture, schemaFourAppendFaultsPreserveLedgerAndRequestId) {
  using namespace bte::results;
  using bte::results::testing::FailurePoint;
  const auto ledger = tradingRecords();
  const auto store =
      ResultStore::open(root_ / "SchemaFourAppendFaults", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto writer = store.value()->begin(tradingDescriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("initial", {ledger.front()}).ok());

  const std::array faultCounts{
      std::pair{FailurePoint::recordTransaction, 1U},
      std::pair{FailurePoint::sqlExecution, 2U},
      std::pair{FailurePoint::statementPreparation, 3U},
      std::pair{FailurePoint::textBinding, 5U},
      std::pair{FailurePoint::integerBinding, 4U},
      std::pair{FailurePoint::statementExecution, 2U}};
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      SCOPED_TRACE(static_cast<int>(point));
      SCOPED_TRACE(occurrence);
      bte::results::testing::failAfter(point, occurrence);
      const auto failed =
          writer.value()->appendTradingRecords("end-request", {ledger.back()});
      const bool consumed = !bte::results::testing::failurePending();
      bte::results::testing::clearFailure();
      ASSERT_TRUE(consumed);
      ASSERT_FALSE(failed.ok());
    }
  }
  auto retried = ledger.back();
  std::get<TradingTerminalRecord>(retried.payload).reason =
      TradingTerminalReason::dataExhausted;
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("end-request", {retried}).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
      "DataExhausted");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  ASSERT_EQ(opened.value().tradingRecords.size(), 2U);
  EXPECT_EQ(opened.value().tradingRecords.front(), ledger.front());
  EXPECT_EQ(opened.value().tradingRecords.back(), retried);
}

TEST_F(ResultStoreFixture, schemaFourPreservesFailedAndCanceledTerminalStates) {
  using namespace bte::results;
  const auto store =
      ResultStore::open(root_ / "TradingTerminalStates", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  for (const auto &[status, terminal] :
       {std::pair{RunStatus::canceled, TradingTerminalReason::canceled},
        std::pair{RunStatus::failed, TradingTerminalReason::failed}}) {
    auto ledger = tradingRecords();
    std::get<TradingTerminalRecord>(ledger.back().payload).reason = terminal;
    const auto writer = store.value()->begin(tradingDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->appendTradingRecords("ledger", ledger).ok());
    const auto invalid = writer.value()->finalizeDraft(
        RunStatus::completed,
        {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
        "Mismatched status");
    EXPECT_FALSE(invalid.ok());
    const auto saved = writer.value()->finalizeAndPromote(
        status, {}, status == RunStatus::canceled ? "Canceled" : "Failed");
    ASSERT_TRUE(saved.ok()) << saved.error().message;
    const auto opened = store.value()->openResult(saved.value().resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().status, status);
    EXPECT_EQ(opened.value().tradingRecords, ledger);
    EXPECT_FALSE(opened.value().summary.finalEquityMicrodollars.has_value());
  }
}

TEST_F(ResultStoreFixture, schemaFourRejectsCorruptSavedLedgers) {
  using namespace bte::results;
  struct Mutation final {
    std::string sql;
    std::string expected;
  };
  const std::array mutations{
      Mutation{"DELETE FROM manual_session", "descriptor is missing"},
      Mutation{"UPDATE manual_session SET canonical_json='{}'",
               "descriptor is invalid"},
      Mutation{"DROP TABLE manual_records", "record schema is unavailable"},
      Mutation{"UPDATE manual_records SET sequence=-1 WHERE sequence=0",
               "record sequence is invalid"},
      Mutation{"UPDATE manual_records SET timestamp_ms=0 WHERE sequence=0",
               "record 0 is invalid"},
      Mutation{
          "UPDATE manual_records SET record_type='warning' WHERE sequence=0",
          "record type index is invalid"},
      Mutation{"DELETE FROM manual_records", "initial checkpoint is missing"},
      Mutation{
          "UPDATE manual_records SET canonical_json=replace(canonical_json,"
          "'\"cashMicrodollars\":\"100000000\"',"
          "'\"cashMicrodollars\":\"99999999\"') WHERE sequence=0",
          "initial checkpoint is invalid"},
      Mutation{"DELETE FROM manual_records WHERE sequence=1",
               "no terminal checkpoint"},
      Mutation{
          "UPDATE manual_records SET canonical_json=replace(canonical_json,"
          "'UserEnded','Interrupted') WHERE sequence=1",
          "terminal status is inconsistent"},
  };
  for (std::size_t index = 0; index < mutations.size(); ++index) {
    const auto &mutation = mutations[index];
    SCOPED_TRACE(mutation.sql);
    const auto directory = root_ / ("TradingTamper-" + std::to_string(index));
    const auto store = ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(tradingDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(
        writer.value()->appendTradingRecords("ledger", tradingRecords()).ok());
    const auto saved = writer.value()->finalizeAndPromote(
        RunStatus::completed,
        {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
        "UserEnded");
    ASSERT_TRUE(saved.ok()) << saved.error().message;
    const auto &id = saved.value().resultId;
    executeSql(directory / "Results" / (id + ".bteresult"), mutation.sql);
    const auto opened = store.value()->openResult(id);
    ASSERT_FALSE(opened.ok());
    EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);
    EXPECT_NE(opened.error().message.find(mutation.expected), std::string::npos)
        << opened.error().message;
  }
}

TEST_F(ResultStoreFixture, schemaFourRecoveryAddsInterruptedTerminalRecord) {
  const auto directory = root_ / "SchemaFourRecovery";
  std::string resultId;
  {
    auto store = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(tradingDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    resultId = writer.value()->resultId();
    EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
    ASSERT_TRUE(
        writer.value()
            ->appendTradingRecords("checkpoint", {tradingRecords().front()})
            .ok());
  }

  auto recovered = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  for (const auto &notice : recovered.value()->recoveryNotices()) {
    ADD_FAILURE() << notice.diagnostic;
  }
  const auto drafts = recovered.value()->listDrafts();
  ASSERT_TRUE(drafts.ok()) << drafts.error().message;
  ASSERT_EQ(drafts.value().size(), 1U);
  EXPECT_EQ(drafts.value().front().resultId, resultId);
  EXPECT_EQ(drafts.value().front().status,
            bte::results::RunStatus::interrupted);
  const auto recoveredDraft = recovered.value()->openDraftWithData(resultId);
  ASSERT_TRUE(recoveredDraft.ok()) << recoveredDraft.error().message;
  EXPECT_EQ(recoveredDraft.value().result.status,
            bte::results::RunStatus::interrupted);
  ASSERT_EQ(recoveredDraft.value().result.tradingRecords.size(), 2U);
  ASSERT_TRUE(recovered.value()->publishDraft(resultId).ok());
  const auto opened = recovered.value()->openResult(resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  ASSERT_EQ(opened.value().tradingRecords.size(), 2U);
  EXPECT_TRUE(std::holds_alternative<bte::results::TradingTerminalRecord>(
      opened.value().tradingRecords.back().payload));
  EXPECT_EQ(std::get<bte::results::TradingTerminalRecord>(
                opened.value().tradingRecords.back().payload)
                .reason,
            bte::results::TradingTerminalReason::interrupted);
}

TEST_F(ResultStoreFixture, schemaFourRecoversTerminalTailBeforeFinalization) {
  using namespace bte::results;
  const auto directory = root_ / "SchemaFourTerminalRecovery";
  std::string id;
  const auto ledger = tradingRecords();
  {
    const auto store = ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    const auto writer = store.value()->begin(tradingDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    id = writer.value()->resultId();
    ASSERT_TRUE(writer.value()
                    ->appendTradingRecords("committed-terminal", ledger)
                    .ok());
    bte::results::testing::failNext(
        bte::results::testing::FailurePoint::hashFinalization);
    const auto failed = writer.value()->finalizeDraft(
        RunStatus::completed,
        {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
        "UserEnded");
    bte::results::testing::clearFailure();
    ASSERT_FALSE(failed.ok());
  }

  const auto store = ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  EXPECT_TRUE(store.value()->recoveryNotices().empty());
  const auto draft = store.value()->openDraftWithData(id);
  ASSERT_TRUE(draft.ok()) << draft.error().message;
  EXPECT_EQ(draft.value().result.status, RunStatus::interrupted);
  const auto &recovered = draft.value().result.tradingRecords;
  ASSERT_EQ(recovered.size(), 2U);
  EXPECT_EQ(recovered.front(), ledger.front());
  EXPECT_EQ(std::get<TradingTerminalRecord>(recovered.back().payload).reason,
            TradingTerminalReason::interrupted);
  const auto saved = store.value()->publishDraft(id);
  ASSERT_TRUE(saved.ok()) << saved.error().message;
  EXPECT_EQ(saved.value().resultId, id);
}

TEST_F(ResultStoreFixture, schemaFourDraftReportsMissingAndCorruptInputs) {
  using namespace bte::results;
  using bte::core::ErrorCode;
  const auto directory = root_ / "TradingDraftInputFailures";
  const auto store = ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto invalidId = store.value()->openDraftWithData("../invalid");
  ASSERT_FALSE(invalidId.ok());
  EXPECT_EQ(invalidId.error().code, ErrorCode::invalidArgument);
  const auto missing = store.value()->openDraftWithData(std::string(32, 'a'));
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.error().code, ErrorCode::notFound);

  const auto writer = store.value()->begin(tradingDescriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const auto ledger = tradingRecords();
  ASSERT_TRUE(writer.value()->appendTradingRecords("ledger", ledger).ok());
  const auto saved = writer.value()->finalizeDraft(
      RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
      "UserEnded");
  ASSERT_TRUE(saved.ok()) << saved.error().message;
  const auto &id = saved.value().resultId;
  const auto path = directory / "Drafts" / (id + ".bteresult");
  const auto segment = root_ / "Data" / "Segments" /
                       (selection_.spans.front().segmentId + ".btedata");
  const auto hidden = root_ / "HiddenSegment.btedata";
  std::filesystem::rename(segment, hidden);
  const auto missingData = store.value()->openDraftWithData(id);
  std::filesystem::rename(hidden, segment);
  ASSERT_FALSE(missingData.ok());
  EXPECT_EQ(missingData.error().code, ErrorCode::dataSnapshotUnavailable);
  const auto retried = store.value()->openDraftWithData(id);
  ASSERT_TRUE(retried.ok()) << retried.error().message;
  EXPECT_EQ(retried.value().result.tradingRecords, ledger);
  executeSql(path, "UPDATE manual_session SET canonical_json='{}'");
  const auto corrupt = store.value()->openDraftWithData(id);
  ASSERT_FALSE(corrupt.ok());
  EXPECT_EQ(corrupt.error().code, ErrorCode::schemaMismatch);
  EXPECT_TRUE(std::filesystem::exists(path));
}

TEST_F(ResultStoreFixture,
       schemaFourUnavailableDataRetainsValidatedTradingIdentity) {
  using namespace bte::results;
  const auto directory = root_ / "UnavailableTradingIdentity";
  auto store = ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(tradingDescriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(
      writer.value()->appendTradingRecords("ledger", tradingRecords()).ok());
  const auto saved = writer.value()->finalizeAndPromote(
      RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0},
      "UserEnded");
  ASSERT_TRUE(saved.ok());
  auto original = store.value()->list();
  ASSERT_TRUE(original.ok());
  ASSERT_EQ(original.value().size(), 1U);
  EXPECT_TRUE(original.value().front().available);
  const auto segment = root_ / "Data" / "Segments" /
                       (selection_.spans.front().segmentId + ".btedata");
  const auto hidden = root_ / "HiddenTradingSegment.btedata";
  std::filesystem::rename(segment, hidden);
  for (const bool clearIndex : {false, true}) {
    if (clearIndex) {
      executeSql(directory / "Catalog.sqlite3",
                 "DELETE FROM validated_artifacts");
    }
    const auto unavailable = store.value()->list();
    ASSERT_TRUE(unavailable.ok());
    ASSERT_EQ(unavailable.value().size(), 1U);
    EXPECT_FALSE(unavailable.value().front().available);
    EXPECT_EQ(unavailable.value().front().strategyId, "manual-trading");
    EXPECT_TRUE(unavailable.value().front().displayName.empty());
    EXPECT_TRUE(unavailable.value().front().universe.empty());
  }
  const auto artifact =
      directory / "Results" / (saved.value().resultId + ".bteresult");
  executeSql(artifact, "UPDATE manual_session SET canonical_json='{}'");
  const auto corrupt = store.value()->list();
  ASSERT_TRUE(corrupt.ok());
  ASSERT_EQ(corrupt.value().size(), 1U);
  EXPECT_FALSE(corrupt.value().front().available);
  EXPECT_TRUE(corrupt.value().front().strategyId.empty());
  std::filesystem::rename(hidden, segment);
}

TEST_F(ResultStoreFixture, schemaFourRecoveryPreservesInvalidTerminalTails) {
  using namespace bte::results;
  const std::array mutations{
      std::string{"UPDATE manual_records SET canonical_json=replace("
                  "canonical_json,'UserEnded','Interrupted') WHERE sequence=1"},
      std::string{"UPDATE manual_records SET canonical_json=replace("
                  "canonical_json,'\"finalBarIndex\":0',"
                  "'\"finalBarIndex\":1') WHERE sequence=1"},
  };
  for (std::size_t index = 0; index < mutations.size(); ++index) {
    const auto directory =
        root_ / ("InvalidTradingTerminal-" + std::to_string(index));
    std::string id;
    {
      auto store = ResultStore::open(directory, root_ / "Data");
      ASSERT_TRUE(store.ok());
      auto writer = store.value()->begin(tradingDescriptor());
      ASSERT_TRUE(writer.ok());
      id = writer.value()->resultId();
      ASSERT_TRUE(writer.value()
                      ->appendTradingRecords("ledger", tradingRecords())
                      .ok());
    }
    const auto staging = directory / "Staging" / (id + ".bteresult");
    executeSql(staging, mutations[index]);
    auto recovered = ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(recovered.ok());
    ASSERT_EQ(recovered.value()->recoveryNotices().size(), 1U);
    EXPECT_TRUE(std::filesystem::exists(staging));
    const auto drafts = recovered.value()->listDrafts();
    ASSERT_TRUE(drafts.ok());
    EXPECT_TRUE(drafts.value().empty());
  }
}

TEST_F(ResultStoreFixture,
       schemaFourBeginRollsBackTradingSessionMetadataFaults) {
  using namespace bte::results;
  using bte::results::testing::FailurePoint;
  const auto directory = root_ / "TradingDescriptorFaults";
  const auto store = ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto descriptor = tradingDescriptor();
  const std::array faultCounts{
      std::pair{FailurePoint::statementPreparation, 6U},
      std::pair{FailurePoint::textBinding, 15U},
      std::pair{FailurePoint::statementExecution, 6U},
      std::pair{FailurePoint::sqlExecution, 13U}};
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t attempt = 0; attempt < count; ++attempt) {
      SCOPED_TRACE(static_cast<int>(point));
      SCOPED_TRACE(attempt);
      bte::results::testing::failAfter(point, attempt);
      const auto writer = store.value()->begin(descriptor);
      const bool consumed = !bte::results::testing::failurePending();
      bte::results::testing::clearFailure();
      ASSERT_TRUE(consumed);
      ASSERT_FALSE(writer.ok());
    }
  }
  const auto drafts = store.value()->listDrafts();
  ASSERT_TRUE(drafts.ok()) << drafts.error().message;
  EXPECT_TRUE(drafts.value().empty());
  const auto retried = store.value()->begin(descriptor);
  ASSERT_TRUE(retried.ok()) << retried.error().message;
  EXPECT_TRUE(
      retried.value()->appendTradingRecords("ledger", tradingRecords()).ok());
}

TEST_F(ResultStoreFixture, schemaFourInterruptedRecoveryRetriesSqlFailures) {
  using namespace bte::results;
  using bte::results::testing::FailurePoint;
  const auto records = tradingRecords();
  const std::array faultCounts{
      std::pair{FailurePoint::databaseOpen, 4U},
      std::pair{FailurePoint::sqlExecution, 11U},
      std::pair{FailurePoint::statementPreparation, 19U},
      std::pair{FailurePoint::textBinding, 2U},
      std::pair{FailurePoint::integerBinding, 2U},
      std::pair{FailurePoint::statementExecution, 1U}};
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      const auto label = std::to_string(static_cast<int>(point)) + "-" +
                         std::to_string(occurrence);
      SCOPED_TRACE(label);
      const auto directory = root_ / ("TradingRecovery-" + label);
      std::string resultId;
      {
        const auto store = ResultStore::open(directory, root_ / "Data");
        ASSERT_TRUE(store.ok()) << store.error().message;
        const auto writer = store.value()->begin(tradingDescriptor());
        ASSERT_TRUE(writer.ok()) << writer.error().message;
        resultId = writer.value()->resultId();
        EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
        ASSERT_TRUE(
            writer.value()->appendTradingRecords("ledger", records).ok());
      }
      bte::results::testing::failAfter(point, occurrence);
      const auto recovered = ResultStore::open(directory, root_ / "Data");
      const bool consumed = !bte::results::testing::failurePending();
      bte::results::testing::clearFailure();
      EXPECT_TRUE(consumed);
      if (recovered.ok()) {
        const auto catalog = recovered.value()->list();
        ASSERT_TRUE(catalog.ok()) << catalog.error().message;
        EXPECT_TRUE(catalog.value().empty());
      }
      const auto retried = ResultStore::open(directory, root_ / "Data");
      ASSERT_TRUE(retried.ok()) << retried.error().message;
      const auto draft = retried.value()->openDraftWithData(resultId);
      ASSERT_TRUE(draft.ok()) << draft.error().message;
      EXPECT_EQ(draft.value().result.status, RunStatus::interrupted);
      ASSERT_EQ(draft.value().result.tradingRecords.size(), 2U);
      EXPECT_EQ(draft.value().result.tradingRecords.front(), records.front());
    }
  }
}

TEST_F(ResultStoreFixture,
       schemaFourRecoveryPreservesAcceptedActionsPendingAfterLastCheckpoint) {
  using namespace bte::results;
  const auto directory = root_ / "SchemaFourPendingActionRecovery";
  std::string resultId;
  {
    auto store = ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(tradingDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    resultId = writer.value()->resultId();
    EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
    auto records = tradingRecords();
    ASSERT_TRUE(writer.value()
                    ->appendTradingRecords("checkpoint", {records.front()})
                    .ok());
    const TradingRecord acceptedAction{
        .sequence = 1,
        .timestamp = records.front().timestamp,
        .payload =
            TradingActionRecord{
                .actionOrdinal = 0,
                .sourceBarIndex = 0,
                .effectiveBarIndex = 1,
                .kind = TradingActionKind::buyShares,
                .orderId = "pending-buy",
                .side = OrderSide::buy,
                .quantityShares = 5,
                .stopLossNanodollars = std::nullopt,
                .takeProfitNanodollars = std::nullopt,
            },
    };
    ASSERT_TRUE(writer.value()
                    ->appendTradingRecords("accepted-action", {acceptedAction})
                    .ok());
  }

  auto recovered = ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_TRUE(recovered.value()->recoveryNotices().empty());
  const auto draft = recovered.value()->openDraftWithData(resultId);
  ASSERT_TRUE(draft.ok()) << draft.error().message;
  const auto &ledger = draft.value().result.tradingRecords;
  ASSERT_EQ(ledger.size(), 4U);
  EXPECT_TRUE(std::holds_alternative<TradingActionRecord>(ledger[1].payload));
  EXPECT_TRUE(
      std::holds_alternative<TradingPortfolioRecord>(ledger[2].payload));
  EXPECT_EQ(std::get<TradingPortfolioRecord>(ledger[2].payload),
            std::get<TradingPortfolioRecord>(ledger[0].payload));
  ASSERT_TRUE(
      std::holds_alternative<TradingTerminalRecord>(ledger.back().payload));
  EXPECT_EQ(std::get<TradingTerminalRecord>(ledger.back().payload).reason,
            TradingTerminalReason::interrupted);
}

TEST_F(ResultStoreFixture,
       schemaThreePersistsTypedPythonProvenanceAndMatchesIndependentHash) {
  const auto value = schemaThreeDescriptor();
  auto store =
      bte::results::ResultStore::open(root_ / "SchemaThree", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto summary = bte::results::FinalSummary{
      .finalEquityMicrodollars = 100'009'900'000,
      .pnlMicrodollars = 9'900,
  };

  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed, summary, "oracle-v3");

  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  EXPECT_EQ(finalized.value().canonicalResultHash,
            "75cb1b1a021d1c7036f30dcc697e1fbfb19f4adce361656cf409432bb5784363");
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().schemaVersion, 3);
  EXPECT_EQ(opened.value().descriptor, value);
  EXPECT_EQ(opened.value().descriptor.provenance.runtime,
            value.provenance.runtime);
  EXPECT_EQ(opened.value().records, records());
  EXPECT_EQ(opened.value().summary, summary);
  EXPECT_TRUE(opened.value().capabilities.strategyLogs);
}

TEST_F(ResultStoreFixture, schemaThreePersistsMaximumSignedSeedAndReopensIt) {
  constexpr auto maximumSeed = std::numeric_limits<std::int64_t>::max();
  auto value = schemaThreeDescriptor();
  value.provenance.seed = maximumSeed;
  auto store =
      bte::results::ResultStore::open(root_ / "MaximumSeed", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto finalized = createSchemaThreeResult(
      *store.value(), value, bte::results::RunStatus::completed,
      "maximum signed seed round-trip");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto reopened = store.value()->openResult(finalized.value().resultId);

  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value().descriptor.provenance.seed,
            std::optional<std::int64_t>{maximumSeed});
}

TEST_F(ResultStoreFixture,
       schemaThreePersistsAndReopensStarterStrategyProvenance) {
  auto value = schemaThreeDescriptor();
  value.strategyHash = std::string(64, 'c');
  auto &provenance = value.provenance;
  provenance.strategyMode = bte::results::StrategyMode::starter;
  provenance.apiVersion.clear();
  provenance.templateVersion.clear();
  provenance.canonicalParametersJson = "{}";
  provenance.sourceUtf8.clear();
  provenance.sourceHash.clear();
  provenance.runtime.reset();
  for (const auto *key : {"runtimeProfile", "runtimePackages", "strategyApi",
                          "strategyArtifact", "strategyTemplate"}) {
    provenance.provenanceAvailability.at(key) =
        bte::results::ProvenanceAvailabilityState::legacyUnrecorded;
  }

  auto store = bte::results::ResultStore::open(root_ / "StarterProvenance",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto opened = store.value()->openResult(finalized.value().resultId);

  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().descriptor.provenance.strategyMode,
            bte::results::StrategyMode::starter);
  EXPECT_EQ(opened.value().descriptor.provenance.canonicalParametersJson, "{}");
  EXPECT_EQ(opened.value().descriptor.provenance.runtime, std::nullopt);
}

TEST_F(ResultStoreFixture, schemaThreeRejectsMissingTerminalDiagnosticsState) {
  auto store = bte::results::ResultStore::open(root_ / "MissingTerminalState",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto finalized = createSchemaThreeResult(
      *store.value(), schemaThreeDescriptor(),
      bte::results::RunStatus::completed, "terminal state integrity");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto resultPath = root_ / "MissingTerminalState" / "Results" /
                          (finalized.value().resultId + ".bteresult");
  executeSql(resultPath, "DELETE FROM schema3_terminal_state");

  const auto opened = store.value()->openResult(finalized.value().resultId);

  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_NE(
      opened.error().message.find("terminal diagnostics state is missing"),
      std::string::npos);
}

TEST_F(ResultStoreFixture,
       schemaThreeRejectsMalformedPersistedProvenanceWithoutOpeningIt) {
  using ProvenanceMutation =
      std::pair<std::string_view, std::function<void(nlohmann::json &)>>;
  const std::vector<ProvenanceMutation> mutations{
      {"availability is not an object",
       [](auto &value) { value["provenanceAvailability"] = nullptr; }},
      {"availability state is unknown",
       [](auto &value) {
         value["provenanceAvailability"]["seed"] = "unknown";
       }},
      {"runtime package is not an object",
       [](auto &value) { value["runtime"]["packages"][0] = nullptr; }},
      {"optional scalar has the wrong type",
       [](auto &value) { value["costProfile"] = nlohmann::json::array(); }},
  };

  for (const auto &[name, mutate] : mutations) {
    const auto storeRoot = root_ / ("MalformedProvenance-" + std::string{name});
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    const auto finalized = createSchemaThreeResult(
        *store.value(), schemaThreeDescriptor(),
        bte::results::RunStatus::completed, "malformed provenance fixture");
    ASSERT_TRUE(finalized.ok()) << finalized.error().message;
    const auto path =
        storeRoot / "Results" / (finalized.value().resultId + ".bteresult");
    ASSERT_TRUE(rewriteStoredProvenance(path, mutate)) << name;

    const auto opened = store.value()->openResult(finalized.value().resultId);

    ASSERT_FALSE(opened.ok()) << name;
    EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch)
        << name;
  }

  const auto storeRoot = root_ / "MalformedProvenanceEncoding";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto finalized = createSchemaThreeResult(
      *store.value(), schemaThreeDescriptor(),
      bte::results::RunStatus::completed, "invalid provenance encoding");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto path =
      storeRoot / "Results" / (finalized.value().resultId + ".bteresult");
  executeSqlText(path, "UPDATE schema3_provenance SET canonical_json=?1", "[]");

  const auto opened = store.value()->openResult(finalized.value().resultId);

  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);
}

TEST_F(ResultStoreFixture,
       schemaThreeRunningPythonResultRecoversWithTerminalStateForReplay) {
  const auto storeRoot = root_ / "SchemaThreeRunningRecovery";
  std::string resultId;
  {
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(schemaThreeDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    resultId = writer.value()->resultId();
    EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
    ASSERT_TRUE(writer.value()->append(records()).ok());
  }

  auto recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  const auto published = recovered.value()->publishDraft(resultId);
  ASSERT_TRUE(published.ok()) << published.error().message;
  const auto opened = recovered.value()->openResult(resultId);

  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().schemaVersion, 3);
  EXPECT_EQ(opened.value().status, bte::results::RunStatus::interrupted);
  EXPECT_EQ(opened.value().descriptor.provenance.strategyMode,
            bte::results::StrategyMode::python);
  EXPECT_EQ(opened.value().records, records());
  EXPECT_FALSE(opened.value().summary.diagnosticsComplete);
}

TEST_F(ResultStoreFixture,
       schemaThreeRejectsInvalidMigrationOriginAndModeAssociations) {
  const auto storeRoot = root_ / "InvalidMigrationOrigin";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto source = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "schema-2 migration source");
  ASSERT_TRUE(source.ok()) << source.error().message;

  const auto migrated =
      store.value()->migrateSchema2Copy(source.value().resultId);
  ASSERT_TRUE(migrated.ok()) << migrated.error().message;
  const auto path =
      storeRoot / "Results" / (migrated.value().resultId + ".bteresult");
  executeSql(path, "UPDATE schema3_migration_origin "
                   "SET source_result_id='invalid'");
  const auto invalidIdentity =
      store.value()->openResult(migrated.value().resultId);
  ASSERT_FALSE(invalidIdentity.ok());
  EXPECT_EQ(invalidIdentity.error().code, bte::core::ErrorCode::schemaMismatch);

  const auto migratedAgain =
      store.value()->migrateSchema2Copy(source.value().resultId);
  ASSERT_TRUE(migratedAgain.ok()) << migratedAgain.error().message;
  const auto duplicatePath =
      storeRoot / "Results" / (migratedAgain.value().resultId + ".bteresult");
  executeSql(duplicatePath, "INSERT INTO schema3_migration_origin "
                            "SELECT source_result_id,source_canonical_hash "
                            "FROM schema3_migration_origin");
  const auto duplicateOrigin =
      store.value()->openResult(migratedAgain.value().resultId);
  ASSERT_FALSE(duplicateOrigin.ok());
  EXPECT_EQ(duplicateOrigin.error().code, bte::core::ErrorCode::schemaMismatch);

  const auto migratedWithModeMismatch =
      store.value()->migrateSchema2Copy(source.value().resultId);
  ASSERT_TRUE(migratedWithModeMismatch.ok())
      << migratedWithModeMismatch.error().message;
  const auto modePath =
      storeRoot / "Results" /
      (migratedWithModeMismatch.value().resultId + ".bteresult");
  ASSERT_TRUE(rewriteStoredProvenance(modePath, [](auto &provenance) {
    provenance["strategyMode"] = "starter";
  }));
  const auto modeMismatch =
      store.value()->openResult(migratedWithModeMismatch.value().resultId);
  ASSERT_FALSE(modeMismatch.ok());
  EXPECT_EQ(modeMismatch.error().code, bte::core::ErrorCode::schemaMismatch);
}

TEST_F(ResultStoreFixture,
       schemaThreeProvenancePersistencePropagatesDatabaseFailures) {
  using bte::results::testing::FailurePoint;
  const std::vector<std::pair<FailurePoint, std::uint32_t>> failures{
      {FailurePoint::statementPreparation, 5},
      {FailurePoint::textBinding, 14},
      {FailurePoint::statementExecution, 5},
  };

  for (std::size_t index = 0; index < failures.size(); ++index) {
    const auto storeRoot =
        root_ / ("SchemaThreeProvenanceFailure-" + std::to_string(index));
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    const auto &failure = failures.at(index);
    const auto point = failure.first;
    const auto skip = failure.second;
    bte::results::testing::failAfter(point, skip);

    const auto writer = store.value()->begin(schemaThreeDescriptor());

    const auto failureConsumed = !bte::results::testing::failurePending();
    bte::results::testing::clearFailure();
    EXPECT_TRUE(failureConsumed) << index;
    EXPECT_FALSE(writer.ok()) << index;
  }
}

TEST_F(ResultStoreFixture,
       schemaThreeHashesInterruptedAndIncompleteTerminalStatuses) {
  using bte::results::RunStatus;
  auto store = bte::results::ResultStore::open(root_ / "SchemaThreeStatuses",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;

  for (const auto status : {RunStatus::interrupted, RunStatus::incomplete}) {
    auto writer = store.value()->begin(schemaThreeDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->append(records()).ok());
    const auto finalized = writer.value()->finalizeDraft(
        status, bte::results::FinalSummary{}, "recovered terminal state");

    ASSERT_TRUE(finalized.ok()) << finalized.error().message;
    ASSERT_TRUE(store.value()->publishDraft(finalized.value().resultId).ok());
    const auto opened = store.value()->openResult(finalized.value().resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().status, status);
    EXPECT_EQ(opened.value().canonicalResultHash,
              finalized.value().canonicalResultHash);
    EXPECT_EQ(opened.value().records, records());
  }
}

TEST_F(ResultStoreFixture,
       schemaThreeReopensPythonDiagnosticsAndTheirCompletenessState) {
  auto value = schemaThreeDescriptor();
  auto store =
      bte::results::ResultStore::open(root_ / "Diagnostics", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const std::vector<bte::results::CanonicalRecord> diagnostics{
      {.sequence = 0,
       .timestamp = timestamp("2024-01-01 23:00:00+00:00"),
       .symbol = "SYN",
       .family = bte::results::RecordFamily::log,
       .text =
           R"({"fields":{"phase":"decision"},"hook":"on_market","level":"warning","message":"before failure"})"},
      {.sequence = 1,
       .timestamp = timestamp("2024-01-01 23:00:00+00:00"),
       .symbol = "SYN",
       .family = bte::results::RecordFamily::terminalDiagnostic,
       .text =
           R"({"errorCode":"strategyRuntimeError","hook":"on_market","message":"deliberate failure","omittedBytes":0,"omittedEntries":0,"sourceColumn":null,"sourceLine":12,"traceback":"Traceback (most recent call last):\n  File \"strategy.py\", line 12\nValueError: deliberate failure"})"},
  };
  ASSERT_TRUE(writer.value()->append(diagnostics).ok());

  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed,
      bte::results::FinalSummary{.finalEquityMicrodollars = std::nullopt,
                                 .diagnosticsComplete = false},
      "deliberate failure");

  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto reopened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value().records, diagnostics);
  EXPECT_EQ(reopened.value().summary.diagnosticsComplete, false);
  EXPECT_TRUE(reopened.value().capabilities.strategyLogs);
  EXPECT_EQ(reopened.value().canonicalResultHash,
            finalized.value().canonicalResultHash);
}

TEST_F(ResultStoreFixture, schemaThreeRejectsMalformedProvenanceBeforeStaging) {
  const auto store = bte::results::ResultStore::open(
      root_ / "SchemaThreeInvalid", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto invalidSourceHash = schemaThreeDescriptor();
  invalidSourceHash.provenance.sourceHash = std::string(64, '0');
  EXPECT_FALSE(store.value()->begin(invalidSourceHash).ok());

  auto mismatchedStrategyHash = schemaThreeDescriptor();
  mismatchedStrategyHash.strategyHash =
      bte::core::sha256("different Python source");
  EXPECT_FALSE(store.value()->begin(mismatchedStrategyHash).ok());
  EXPECT_TRUE(
      std::filesystem::is_empty(root_ / "SchemaThreeInvalid" / "Staging"));

  auto invalidManifest = schemaThreeDescriptor();
  invalidManifest.provenance.runtime->manifestHash = std::string(64, '0');
  EXPECT_FALSE(store.value()->begin(invalidManifest).ok());

  auto invalidParameters = schemaThreeDescriptor();
  invalidParameters.provenance.canonicalParametersJson =
      R"({"quantity":1,"fast_period":2,"slow_period":3})";
  EXPECT_FALSE(store.value()->begin(invalidParameters).ok());

  auto invalidPackage = schemaThreeDescriptor();
  invalidPackage.provenance.runtime->packages.front().artifactHash =
      std::string(64, '0');
  EXPECT_FALSE(store.value()->begin(invalidPackage).ok());
}

TEST_F(ResultStoreFixture,
       schemaThreeRejectsInvalidRuntimeAndStrategyContractsBeforeStaging) {
  using bte::results::ProvenanceAvailabilityState;
  using bte::results::RunDescriptor;
  using DescriptorMutation = std::function<void(RunDescriptor &)>;
  using ManifestMutation = std::function<void(nlohmann::json &)>;

  auto store = bte::results::ResultStore::open(
      root_ / "SchemaThreeRuntimeInvalid", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto expectRejected = [&store](const RunDescriptor &invalid) {
    const auto rejected = store.value()->begin(invalid);
    EXPECT_FALSE(rejected.ok());
    if (!rejected.ok()) {
      EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
    }
  };
  const std::vector<DescriptorMutation> invalidDescriptors{
      [](auto &value) { value.provenance.timeframe = "ohlcv-1d"; },
      [](auto &value) { value.provenance.engineBuild.reset(); },
      [](auto &value) { value.provenance.engineBuild = ""; },
      [](auto &value) { value.provenance.seed.reset(); },
      [](auto &value) { value.provenance.costProfile = std::string{}; },
      [](auto &value) { value.provenance.commissionRatePartsPerBillion = -1; },
      [](auto &value) { value.provenance.slippageRatePartsPerBillion = -1; },
      [](auto &value) {
        value.provenance.strategyMode =
            static_cast<bte::results::StrategyMode>(99);
      },
      [](auto &value) {
        value.provenance.provenanceAvailability["costs"] =
            ProvenanceAvailabilityState::legacyUnrecorded;
      },
      [](auto &value) {
        value.provenance.provenanceAvailability["strategyApi"] =
            ProvenanceAvailabilityState::legacyUnrecorded;
      },
      [](auto &value) {
        value.provenance.provenanceAvailability["unknown"] =
            ProvenanceAvailabilityState::recorded;
      },
      [](auto &value) {
        value.provenance.provenanceAvailability.erase("costs");
        value.provenance.provenanceAvailability.emplace(
            "unrecognized", ProvenanceAvailabilityState::recorded);
      },
      [](auto &value) {
        value.provenance.provenanceAvailability["aggregationPolicy"] =
            static_cast<ProvenanceAvailabilityState>(99);
      },
      [](auto &value) { value.provenance.canonicalParametersJson = "null"; },
      [](auto &value) {
        value.provenance.canonicalParametersJson =
            std::string(64U * 1024U + 1U, 'x');
      },
      [](auto &value) { value.provenance.sourceUtf8 = "source\rwith-cr"; },
      [](auto &value) { value.provenance.sourceUtf8 = "\xef\xbb\xbfsource"; },
      [](auto &value) { value.provenance.sourceUtf8 = std::string(1, '\0'); },
      [](auto &value) {
        value.provenance.sourceUtf8 = std::string(1024U * 1024U + 1U, 'x');
      },
      [](auto &value) {
        value.provenance.sourceUtf8 = std::string(1, static_cast<char>(0xff));
        value.provenance.sourceHash =
            bte::core::sha256(value.provenance.sourceUtf8);
        value.strategyHash = value.provenance.sourceHash;
      },
      [](auto &value) { value.provenance.sourceHash = std::string(64, '0'); },
      [](auto &value) { value.provenance.canonicalPlanJson = "{}"; },
      [](auto &value) { value.provenance.planHash = "invalid"; },
      [](auto &value) { value.provenance.runtime.reset(); },
      [](auto &value) {
        value.provenance.runtime->canonicalManifestJson = "[]";
        value.provenance.runtime->manifestHash = bte::core::sha256("[]");
      },
      [](auto &value) {
        value.provenance.runtime->canonicalManifestJson =
            std::string(1024U * 1024U + 1U, 'x');
      },
      [](auto &value) {
        value.provenance.strategyMode = bte::results::StrategyMode::starter;
      },
      [](auto &value) { value.provenance.runtime->profileId.clear(); },
      [](auto &value) { value.provenance.runtime->pythonVersion.clear(); },
      [](auto &value) { value.provenance.runtime->pythonAbi.clear(); },
      [](auto &value) {
        value.provenance.runtime->stockbtSourceHash = std::string(64, '0');
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().name = "stockbt";
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().artifactHash = "invalid";
      },
      [](auto &value) {
        value.provenance.runtime->packages.erase(std::ranges::find(
            value.provenance.runtime->packages, std::string{"stockbt"},
            &bte::results::RuntimePackageIdentity::name));
      },
      [](auto &value) {
        value.provenance.runtime->packages.front().name =
            value.provenance.runtime->packages.back().name;
      },
  };

  for (const auto &mutate : invalidDescriptors) {
    auto invalid = schemaThreeDescriptor();
    mutate(invalid);
    expectRejected(invalid);
  }

  auto selectable = schemaThreeDescriptor();
  selectable.provenance.strategyMode =
      bte::results::StrategyMode::selectableConditions;
  selectable.provenance.sourceUtf8.clear();
  selectable.provenance.sourceHash.clear();
  selectable.provenance.canonicalPlanJson = R"({"version":1})";
  selectable.provenance.planHash =
      bte::core::sha256(selectable.provenance.canonicalPlanJson);
  selectable.provenance.runtime.reset();
  expectRejected([&] {
    auto invalid = selectable;
    invalid.provenance.canonicalPlanJson = "{";
    return invalid;
  }());
  expectRejected([&] {
    auto invalid = selectable;
    invalid.provenance.canonicalPlanJson = "null";
    invalid.provenance.planHash =
        bte::core::sha256(invalid.provenance.canonicalPlanJson);
    return invalid;
  }());
  expectRejected([&] {
    auto invalid = selectable;
    invalid.provenance.canonicalPlanJson = R"({"version":1,"condition":"buy"})";
    invalid.provenance.planHash =
        bte::core::sha256(invalid.provenance.canonicalPlanJson);
    return invalid;
  }());
  auto validSelectable = store.value()->begin(selectable);
  ASSERT_TRUE(validSelectable.ok()) << validSelectable.error().message;
  ASSERT_TRUE(validSelectable.value()->append(records()).ok());
  const auto selectableResult = validSelectable.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(selectableResult.ok()) << selectableResult.error().message;
  const auto reopenedSelectable =
      store.value()->openResult(selectableResult.value().resultId);
  ASSERT_TRUE(reopenedSelectable.ok()) << reopenedSelectable.error().message;
  EXPECT_EQ(reopenedSelectable.value().descriptor.provenance.strategyMode,
            bte::results::StrategyMode::selectableConditions);
  EXPECT_EQ(reopenedSelectable.value().descriptor.provenance.planHash,
            selectable.provenance.planHash);
  expectRejected([&] {
    auto invalid = selectable;
    invalid.provenance.apiVersion.clear();
    return invalid;
  }());

  auto legacy = schemaThreeDescriptor();
  legacy.provenance.strategyMode = bte::results::StrategyMode::legacyUnrecorded;
  legacy.provenance.canonicalParametersJson = "null";
  legacy.provenance.runtime.reset();
  expectRejected(legacy);

  const std::vector<ManifestMutation> invalidManifests{
      [](auto &manifest) { manifest["schemaVersion"] = 2; },
      [](auto &manifest) { manifest["platform"] = "linux"; },
      [](auto &manifest) { manifest["architecture"] = "x86_64"; },
      [](auto &manifest) { manifest["stockbtApiVersion"] = "2"; },
      [](auto &manifest) { manifest["profileBuilderVersion"] = ""; },
      [](auto &manifest) { manifest["pythonExecutable"] = ""; },
      [](auto &manifest) {
        manifest["installedFiles"] = nlohmann::json::array();
      },
      [](auto &manifest) { manifest["profileId"] = "wrong-profile"; },
      [](auto &manifest) { manifest["pythonVersion"] = "3.12"; },
      [](auto &manifest) { manifest["pythonAbi"] = "cp312"; },
      [](auto &manifest) {
        manifest["stockbtSourceSha256"] = std::string(64, '0');
      },
      [](auto &manifest) { manifest["installedFiles"][0] = "not-an-object"; },
      [](auto &manifest) { manifest["installedFiles"][0].erase("path"); },
      [](auto &manifest) { manifest["installedFiles"][0]["path"] = ""; },
      [](auto &manifest) {
        manifest["installedFiles"][0]["sha256"] = "invalid";
      },
      [](auto &manifest) {
        manifest["installedFiles"].push_back(manifest["installedFiles"][0]);
      },
      [](auto &manifest) { manifest["components"][0] = "not-an-object"; },
      [](auto &manifest) {
        manifest["components"][0]["licenses"] = nlohmann::json::array();
      },
      [](auto &manifest) { manifest["components"][0].erase("upstreamUrl"); },
      [](auto &manifest) { manifest["components"] = nlohmann::json::array(); },
  };
  for (const auto &mutate : invalidManifests) {
    auto invalid = schemaThreeDescriptor();
    auto parsed = bte::core::parseCanonicalJson(
        invalid.provenance.runtime->canonicalManifestJson);
    ASSERT_TRUE(parsed.ok()) << parsed.error().message;
    auto manifest = std::move(parsed).value();
    mutate(manifest);
    const auto canonical = bte::core::serializeCanonicalJson(manifest);
    ASSERT_TRUE(canonical.ok()) << canonical.error().message;
    invalid.provenance.runtime->canonicalManifestJson = canonical.value();
    invalid.provenance.runtime->manifestHash =
        bte::core::sha256(canonical.value());
    expectRejected(invalid);
  }

  EXPECT_TRUE(std::filesystem::is_empty(root_ / "SchemaThreeRuntimeInvalid" /
                                        "Staging"));
}

TEST_F(ResultStoreFixture,
       schemaThreeRequiresRuntimeStockbtHashToMatchThePackageIdentity) {
  const auto directory = root_ / "SchemaThreeStockbtHashMismatch";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto invalid = schemaThreeDescriptor();
  auto parsed = bte::core::parseCanonicalJson(
      invalid.provenance.runtime->canonicalManifestJson);
  ASSERT_TRUE(parsed.ok()) << parsed.error().message;
  auto manifest = std::move(parsed).value();
  const auto mismatchedHash = std::string(64, '0');
  manifest["stockbtSourceSha256"] = mismatchedHash;
  const auto canonical = bte::core::serializeCanonicalJson(manifest);
  ASSERT_TRUE(canonical.ok()) << canonical.error().message;
  invalid.provenance.runtime->stockbtSourceHash = mismatchedHash;
  invalid.provenance.runtime->canonicalManifestJson = canonical.value();
  invalid.provenance.runtime->manifestHash =
      bte::core::sha256(canonical.value());

  const auto rejected = store.value()->begin(invalid);

  ASSERT_FALSE(rejected.ok());
  EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_TRUE(std::filesystem::is_empty(directory / "Staging"));
}

TEST_F(ResultStoreFixture,
       schemaThreeRejectsTamperedProvenanceAndUnknownMajorVersion) {
  auto store = bte::results::ResultStore::open(root_ / "SchemaThreeTamper",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto create = [&]() {
    auto writer = store.value()->begin(schemaThreeDescriptor());
    EXPECT_TRUE(writer.ok()) << writer.error().message;
    EXPECT_TRUE(writer.value()->append(records()).ok());
    auto finalized = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    EXPECT_TRUE(finalized.ok()) << finalized.error().message;
    return finalized.value().resultId;
  };
  const auto tamperedProvenanceId = create();
  executeSql(root_ / "SchemaThreeTamper" / "Results" /
                 (tamperedProvenanceId + ".bteresult"),
             "UPDATE schema3_provenance SET canonical_json="
             "replace(canonical_json,'fixture-build-1','fixture-build-2')");
  const auto tamperedProvenance =
      store.value()->openResult(tamperedProvenanceId);
  ASSERT_FALSE(tamperedProvenance.ok());
  EXPECT_EQ(tamperedProvenance.error().code,
            bte::core::ErrorCode::schemaMismatch);

  const auto unknownMajorId = create();
  executeSql(root_ / "SchemaThreeTamper" / "Results" /
                 (unknownMajorId + ".bteresult"),
             "UPDATE result_meta SET schema_version=4");
  const auto unknownMajor = store.value()->openResult(unknownMajorId);
  ASSERT_FALSE(unknownMajor.ok());
  EXPECT_EQ(unknownMajor.error().code, bte::core::ErrorCode::schemaMismatch);
}

TEST_F(ResultStoreFixture,
       schemaThreeRejectsMalformedPersistedProvenanceFields) {
  using ProvenanceMutation = std::function<void(nlohmann::json &)>;
  const auto directory = root_ / "SchemaThreeMalformedStoredProvenance";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const std::vector<ProvenanceMutation> invalidMutations{
      [](auto &document) { document["strategyMode"] = "unknown"; },
      [](auto &document) { document["apiVersion"] = 1; },
      [](auto &document) { document.erase("engineBuild"); },
      [](auto &document) { document["costProfile"] = nlohmann::json::array(); },
      [](auto &document) { document["commissionRatePartsPerBillion"] = "01"; },
      [](auto &document) { document["seed"] = "9223372036854775808"; },
      [](auto &document) {
        document["provenanceAvailability"]["costs"] = false;
      },
      [](auto &document) {
        document["provenanceAvailability"]["costs"] = "unknown";
      },
      [](auto &document) { document["runtime"].erase("manifest"); },
      [](auto &document) {
        document["runtime"]["packages"][0]["extra"] = "field";
      },
      [](auto &document) {
        document["runtime"]["packages"][0]["artifactHash"] = 1;
      },
      [](auto &document) { document["runtime"]["packages"] = "invalid"; },
      [](auto &document) { document["runtime"] = false; },
      [](auto &document) { document["unexpected"] = true; },
  };

  for (const auto &mutate : invalidMutations) {
    const auto result = createSchemaThreeResult(
        *store.value(), schemaThreeDescriptor(),
        bte::results::RunStatus::completed, "stored provenance validation");
    ASSERT_TRUE(result.ok()) << result.error().message;
    const auto resultPath =
        directory / "Results" / (result.value().resultId + ".bteresult");
    const auto provenanceBytes =
        queryText(resultPath, "SELECT canonical_json FROM schema3_provenance");
    ASSERT_FALSE(provenanceBytes.empty());
    auto provenance = bte::core::parseCanonicalJson(provenanceBytes);
    ASSERT_TRUE(provenance.ok()) << provenance.error().message;
    auto document = std::move(provenance).value();
    mutate(document);
    const auto serialized = bte::core::serializeCanonicalJson(document);
    ASSERT_TRUE(serialized.ok()) << serialized.error().message;
    executeSqlText(resultPath,
                   "UPDATE schema3_provenance SET canonical_json=?1",
                   serialized.value());

    const auto rejected = store.value()->openResult(result.value().resultId);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::schemaMismatch);
  }
}

TEST_F(ResultStoreFixture,
       schemaThreeBindsAndReopensDiagnosticCompletenessState) {
  auto store = bte::results::ResultStore::open(root_ / "SchemaThreeDiagnostics",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(schemaThreeDescriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto summary = bte::results::FinalSummary{
      .finalEquityMicrodollars = std::nullopt,
      .diagnosticsComplete = false,
  };
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::canceled, summary, "diagnostics-truncated");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_FALSE(opened.value().summary.diagnosticsComplete);

  executeSql(root_ / "SchemaThreeDiagnostics" / "Results" /
                 (finalized.value().resultId + ".bteresult"),
             "UPDATE schema3_terminal_state SET diagnostics_complete=1");
  const auto tampered = store.value()->openResult(finalized.value().resultId);
  ASSERT_FALSE(tampered.ok());
  EXPECT_EQ(tampered.error().code, bte::core::ErrorCode::schemaMismatch);
}

TEST_F(ResultStoreFixture, rejectsInvalidStoreDescriptorAndLifecycleInputs) {
  const auto emptyRoot = bte::results::ResultStore::open({}, root_ / "Data");
  ASSERT_FALSE(emptyRoot.ok());
  EXPECT_EQ(emptyRoot.error().code, bte::core::ErrorCode::invalidArgument);
  const auto emptyData = bte::results::ResultStore::open(root_ / "Store", {});
  ASSERT_FALSE(emptyData.ok());

  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto invalidDescriptor = descriptor();
  invalidDescriptor.universe.clear();
  const auto invalidBegin = store.value()->begin(invalidDescriptor);
  ASSERT_FALSE(invalidBegin.ok());
  EXPECT_EQ(invalidBegin.error().code, bte::core::ErrorCode::invalidArgument);

  for (const auto &invalidId : {std::string{}, std::string(32, 'z')}) {
    EXPECT_FALSE(store.value()->openResult(invalidId).ok());
    EXPECT_FALSE(store.value()->openResultWithData(invalidId).ok());
    EXPECT_FALSE(store.value()->moveToTrash(invalidId).ok());
    EXPECT_FALSE(store.value()->restore(invalidId).ok());
    EXPECT_FALSE(store.value()->purge(invalidId).ok());
  }
  EXPECT_FALSE(store.value()->openResult(std::string(32, '0')).ok());
  EXPECT_FALSE(store.value()->openResultWithData(std::string(32, '0')).ok());
  EXPECT_FALSE(store.value()->purge(std::string(32, '0')).ok());
  EXPECT_FALSE(store.value()->importResult({}).ok());
  EXPECT_FALSE(store.value()->importResult(root_ / "missing.bteresult").ok());
}

TEST_F(ResultStoreFixture,
       savedDisplayNameCanChangeWithoutChangingIdentityOrCanonicalHash) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  auto writerOwner = std::move(writer).value();
  ASSERT_TRUE(writerOwner->append(records()).ok());
  const auto finalized = writerOwner->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  writerOwner.reset();
  const auto published = store.value()->publishDraft(finalized.value().resultId,
                                                     "AAPL May 2018 test");
  ASSERT_TRUE(published.ok()) << published.error().message;
  auto opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, "AAPL May 2018 test");
  EXPECT_EQ(opened.value().canonicalResultHash,
            finalized.value().canonicalResultHash);

  auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok()) << catalog.error().message;
  ASSERT_EQ(catalog.value().size(), 1U);
  EXPECT_EQ(catalog.value().front().displayName, "AAPL May 2018 test");
  ASSERT_TRUE(store.value()
                  ->renameResult(published.value().resultId, "Updated name")
                  .ok());
  opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, "Updated name");
  EXPECT_EQ(opened.value().canonicalResultHash,
            finalized.value().canonicalResultHash);
  const auto repeatedSave = store.value()->publishDraft(
      published.value().resultId, "A different save-time name");
  ASSERT_TRUE(repeatedSave.ok()) << repeatedSave.error().message;
  opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, "Updated name");
  EXPECT_EQ(opened.value().canonicalResultHash,
            finalized.value().canonicalResultHash);
  ASSERT_TRUE(store.value()->moveToTrash(published.value().resultId).ok());
  auto trash = store.value()->listTrash();
  ASSERT_TRUE(trash.ok()) << trash.error().message;
  ASSERT_EQ(trash.value().size(), 1U);
  EXPECT_EQ(trash.value().front().displayName, "Updated name");
  ASSERT_TRUE(store.value()->restore(published.value().resultId).ok());
  opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, "Updated name");
  const auto maxLengthName = std::string(160, 'x');
  ASSERT_TRUE(store.value()
                  ->renameResult(published.value().resultId, maxLengthName)
                  .ok());
  EXPECT_FALSE(
      store.value()->renameResult(published.value().resultId, " ").ok());
  EXPECT_FALSE(
      store.value()
          ->renameResult(published.value().resultId, std::string(161, 'x'))
          .ok());
  EXPECT_FALSE(store.value()
                   ->renameResult(published.value().resultId, "bad\nname")
                   .ok());
  EXPECT_FALSE(
      store.value()
          ->renameResult(published.value().resultId, std::string{"\xC0\xAF", 2})
          .ok());
  for (const auto &validName : std::vector<std::string>{
           std::string{"\xC3\xA9", 2}, std::string{"\xE2\x82\xAC", 3},
           std::string{"\xF0\x9F\x98\x80", 4}}) {
    ASSERT_TRUE(store.value()
                    ->renameResult(published.value().resultId, validName)
                    .ok());
    opened = store.value()->openResult(published.value().resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().displayName, validName);
  }
  for (const auto &invalidName : std::vector<std::string>{
           std::string{"\x80", 1}, std::string{"\xC3", 1},
           std::string{"\xC3x", 2}, std::string{"\xE2\x82", 2},
           std::string{"\xE2\x82x", 3}, std::string{"\xE0\x80\x80", 3},
           std::string{"\xED\xA0\x80", 3}, std::string{"\xF0\x9F\x98", 3},
           std::string{"\xF0\x9F\x98x", 4}, std::string{"\xF0\x80\x80\x80", 4},
           std::string{"\xF4\x90\x80\x80", 4},
           std::string{"\xF5\x80\x80\x80", 4}, std::string{" Leading space"},
           std::string{"Trailing space "}, std::string{"bad\x7Fname", 8}}) {
    EXPECT_FALSE(store.value()
                     ->renameResult(published.value().resultId, invalidName)
                     .ok());
  }
  ASSERT_TRUE(store.value()
                  ->renameResult(published.value().resultId, maxLengthName)
                  .ok());
  opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, maxLengthName);
  EXPECT_EQ(opened.value().canonicalResultHash,
            finalized.value().canonicalResultHash);
}

TEST_F(ResultStoreFixture,
       openResultWithDataReturnsThePersistedExactBarsAndIdentity) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto opened =
      store.value()->openResultWithData(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().result.resultId, finalized.value().resultId);
  EXPECT_EQ(opened.value().result.canonicalResultHash,
            finalized.value().canonicalResultHash);
  EXPECT_EQ(opened.value().selection.identity, selection_);
  ASSERT_EQ(opened.value().selection.bars.size(), 2U);
  EXPECT_EQ(opened.value().selection.bars[0],
            (bte::data::SnapshotBar{.timestamp =
                                        timestamp("2024-01-01 23:00:00+00:00"),
                                    .openNanodollars = 100'000'000'000,
                                    .highNanodollars = 102'000'000'000,
                                    .lowNanodollars = 99'000'000'000,
                                    .closeNanodollars = 101'000'000'000,
                                    .volumeMicroshares = 1'200'000'000}));
  EXPECT_EQ(opened.value().selection.bars[1],
            (bte::data::SnapshotBar{.timestamp =
                                        timestamp("2024-01-02 00:00:00+00:00"),
                                    .openNanodollars = 101'000'000'000,
                                    .highNanodollars = 103'000'000'000,
                                    .lowNanodollars = 100'000'000'000,
                                    .closeNanodollars = 102'000'000'000,
                                    .volumeMicroshares = 2'300'000'000}));
}

TEST_F(ResultStoreFixture,
       savedResultRemainsReadableAfterItsSnapshotIsArchived) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  ASSERT_TRUE(
      bte::data::removeReleaseSnapshot(root_ / "Data", selection_.snapshotId)
          .ok());

  const auto opened =
      store.value()->openResultWithData(finalized.value().resultId);

  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().selection.identity, selection_);
  EXPECT_EQ(opened.value().selection.bars.size(), 2U);
}

TEST_F(ResultStoreFixture,
       openResultWithDataRejectsMissingSegmentWithoutMutatingTheResult) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto segmentPath = root_ / "Data" / "Segments" /
                           (selection_.spans.front().segmentId + ".btedata");
  ASSERT_TRUE(std::filesystem::exists(segmentPath));
  std::filesystem::remove(segmentPath);

  const auto opened =
      store.value()->openResultWithData(finalized.value().resultId);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::dataSnapshotUnavailable);
  EXPECT_TRUE(
      std::filesystem::exists(root_ / "ResultsStore" / "Results" /
                              (finalized.value().resultId + ".bteresult")));
}

TEST_F(ResultStoreFixture,
       publishingNamedDraftWaitsForItsMainDatabaseToContainTheName) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  auto writerOwner = std::move(writer).value();
  ASSERT_TRUE(writerOwner->append(records()).ok());
  const auto finalized = writerOwner->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  writerOwner.reset();

  const auto draftPath = root_ / "ResultsStore" / "Drafts" /
                         (finalized.value().resultId + ".bteresult");
  sqlite3 *rawReader = nullptr;
  ASSERT_EQ(sqlite3_open_v2(draftPath.string().c_str(), &rawReader,
                            SQLITE_OPEN_READONLY, nullptr),
            SQLITE_OK);
  auto reader = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{
      rawReader, &sqlite3_close};
  ASSERT_EQ(sqlite3_exec(reader.get(),
                         "BEGIN; SELECT count(*) FROM sqlite_master", nullptr,
                         nullptr, nullptr),
            SQLITE_OK);

  const auto blocked = store.value()->publishDraft(finalized.value().resultId,
                                                   "Concurrent reader name");
  EXPECT_FALSE(blocked.ok());
  const auto savedPath = root_ / "ResultsStore" / "Results" /
                         (finalized.value().resultId + ".bteresult");
  EXPECT_FALSE(std::filesystem::exists(savedPath));
  ASSERT_EQ(sqlite3_exec(reader.get(), "ROLLBACK", nullptr, nullptr, nullptr),
            SQLITE_OK);
  reader.reset();

  const auto published = store.value()->publishDraft(finalized.value().resultId,
                                                     "Concurrent reader name");
  ASSERT_TRUE(published.ok()) << published.error().message;
  const auto opened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().displayName, "Concurrent reader name");
}

TEST_F(ResultStoreFixture,
       malformedDisplayMetadataIsUnavailableAndCannotBeRenamed) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  auto writerOwner = std::move(writer).value();
  ASSERT_TRUE(writerOwner->append(records()).ok());
  const auto finalized = writerOwner->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  writerOwner.reset();

  const auto &id = finalized.value().resultId;
  const auto invalidName = store.value()->publishDraft(id, " Bad name");
  ASSERT_FALSE(invalidName.ok());
  EXPECT_EQ(invalidName.error().code, bte::core::ErrorCode::invalidArgument);
  const auto published = store.value()->publishDraft(id, "Valid name");
  ASSERT_TRUE(published.ok()) << published.error().message;
  const auto path = root_ / "ResultsStore" / "Results" / (id + ".bteresult");

  executeSql(path, "DELETE FROM result_display_name");
  auto opened = store.value()->openResult(id);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);
  auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok()) << catalog.error().message;
  ASSERT_EQ(catalog.value().size(), 1U);
  EXPECT_FALSE(catalog.value().front().available);
  EXPECT_FALSE(store.value()->renameResult(id, "Replacement").ok());

  executeSql(path, "INSERT INTO result_display_name VALUES(' Bad name')");
  opened = store.value()->openResult(id);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);

  executeSql(path, "UPDATE result_display_name SET name='Valid name'; "
                   "INSERT INTO result_display_name VALUES('Extra row')");
  opened = store.value()->openResult(id);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);

  executeSql(path, "DROP TABLE result_display_name; "
                   "CREATE VIEW result_display_name AS SELECT 'Valid name' AS "
                   "name");
  opened = store.value()->openResult(id);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_TRUE(opened.value().displayName.empty());
  const auto renamed = store.value()->renameResult(id, "Replacement");
  EXPECT_FALSE(renamed.ok());
}

TEST_F(ResultStoreFixture, duplicateDisplayNamesNeverAliasResultIdentity) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  std::vector<std::string> ids;
  for (auto index = 0; index < 2; ++index) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    auto writerOwner = std::move(writer).value();
    ASSERT_TRUE(writerOwner->append(records()).ok());
    const auto finalized = writerOwner->finalizeDraft(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    ASSERT_TRUE(finalized.ok()) << finalized.error().message;
    writerOwner.reset();
    const auto published =
        store.value()->publishDraft(finalized.value().resultId, "Shared name");
    ASSERT_TRUE(published.ok()) << published.error().message;
    ids.push_back(published.value().resultId);
  }
  ASSERT_NE(ids[0], ids[1]);
  const auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok()) << catalog.error().message;
  ASSERT_EQ(catalog.value().size(), 2U);
  for (const auto &summary : catalog.value()) {
    EXPECT_EQ(summary.displayName, "Shared name");
    EXPECT_TRUE(summary.resultId == ids[0] || summary.resultId == ids[1]);
    const auto opened = store.value()->openResult(summary.resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().displayName, "Shared name");
  }
}

TEST_F(ResultStoreFixture,
       preRequestedCancellationRejectsOpenListAndResultReadWithoutMutation) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto artifact = root_ / "ResultsStore" / "Results" /
                        (finalized.value().resultId + ".bteresult");

  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();
  const auto cancelledRoot = root_ / "CancelledStore";
  const auto cancelledOpen = bte::results::ResultStore::open(
      cancelledRoot, root_ / "Data", cancellation.token());
  ASSERT_FALSE(cancelledOpen.ok());
  EXPECT_EQ(cancelledOpen.error().code, bte::core::ErrorCode::cancelled);
  EXPECT_FALSE(std::filesystem::exists(cancelledRoot));

  const auto cancelledList = store.value()->list(cancellation.token());
  ASSERT_FALSE(cancelledList.ok());
  EXPECT_EQ(cancelledList.error().code, bte::core::ErrorCode::cancelled);
  const auto cancelledResult = store.value()->openResult(
      finalized.value().resultId, cancellation.token());
  ASSERT_FALSE(cancelledResult.ok());
  EXPECT_EQ(cancelledResult.error().code, bte::core::ErrorCode::cancelled);
  const auto cancelledResultWithData = store.value()->openResultWithData(
      finalized.value().resultId, cancellation.token());
  ASSERT_FALSE(cancelledResultWithData.ok());
  EXPECT_EQ(cancelledResultWithData.error().code,
            bte::core::ErrorCode::cancelled);
  EXPECT_TRUE(std::filesystem::exists(artifact));
}

TEST_F(ResultStoreFixture,
       cancellationAfterSnapshotReaderOpenStopsExactReadWithoutMutation) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto artifact = root_ / "ResultsStore" / "Results" /
                        (finalized.value().resultId + ".bteresult");

  bte::core::CancellationSource cancellation;
  bte::results::testing::cancelNextOpenResultWithDataAfterReaderOpen(
      &cancellation);
  const auto cancelled = store.value()->openResultWithData(
      finalized.value().resultId, cancellation.token());

  ASSERT_FALSE(cancelled.ok());
  EXPECT_EQ(cancelled.error().code, bte::core::ErrorCode::cancelled);
  EXPECT_TRUE(std::filesystem::exists(artifact));
}

TEST_F(ResultStoreFixture,
       defaultLogRecordRoundTripsItsCanonicalSequenceFamilyAndSide) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;

  bte::results::CanonicalRecord record;
  record.timestamp = timestamp("2024-01-01 23:00:00+00:00");
  record.symbol = "SYN";
  record.text = "strategy diagnostic";
  ASSERT_TRUE(writer.value()->append({record}).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "strategy failed");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  ASSERT_EQ(opened.value().records.size(), 1U);
  EXPECT_EQ(opened.value().records.front().sequence, 0U);
  EXPECT_EQ(opened.value().records.front().family,
            bte::results::RecordFamily::log);
  EXPECT_EQ(opened.value().records.front().side, bte::results::OrderSide::none);
  EXPECT_EQ(opened.value().records.front().text, "strategy diagnostic");
}

TEST_F(ResultStoreFixture,
       descriptorValidationRejectsEveryIdentityAndSpanBoundary) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  std::vector<bte::results::RunDescriptor> invalid;
  auto add = [&](const auto &mutate) {
    auto candidate = descriptor();
    mutate(candidate);
    invalid.push_back(std::move(candidate));
  };
  add([](auto &value) { value.universe = {"SYN", "SYN"}; });
  add([](auto &value) { value.range.end = value.range.start; });
  add([](auto &value) { value.initialCapitalMicrodollars = 0; });
  add([](auto &value) { value.strategyId.clear(); });
  add([](auto &value) { value.strategyHash = "bad"; });
  add([](auto &value) { value.dataSelection.snapshotId = "bad"; });
  add([](auto &value) { value.dataSelection.timeframe = "ohlcv-1d"; });
  add([](auto &value) { value.dataSelection.profile.clear(); });
  add([](auto &value) { value.dataSelection.spans.clear(); });
  add([](auto &value) {
    value.dataSelection.spans.front().segmentOrdinal = 2;
  });
  add([](auto &value) { value.dataSelection.spans.front().symbol.clear(); });
  add([](auto &value) { value.dataSelection.spans.front().segmentId = "bad"; });
  add([](auto &value) {
    value.dataSelection.spans.front().segmentHash = std::string(64, 'f');
  });
  add([](auto &value) { value.dataSelection.spans.front().rowCount = 0; });
  add([](auto &value) {
    value.dataSelection.spans.front().firstTimestamp =
        value.dataSelection.spans.front().lastTimestamp +
        std::chrono::milliseconds{1};
  });
  for (std::size_t index = 0; index < invalid.size(); ++index) {
    const auto begun = store.value()->begin(invalid[index]);
    EXPECT_FALSE(begun.ok()) << index;
    EXPECT_EQ(begun.error().code, bte::core::ErrorCode::invalidArgument)
        << index;
  }
}

TEST_F(ResultStoreFixture, beginAcceptsArchivedExactSelection) {
  auto value = descriptor();
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  std::vector<std::string> segments;
  for (const auto &span : value.dataSelection.spans) {
    segments.push_back(span.segmentId);
  }
  ASSERT_TRUE(retention.value()->acquire("existing-result", segments).ok());
  ASSERT_TRUE(bte::data::removeReleaseSnapshot(root_ / "Data",
                                               value.dataSelection.snapshotId)
                  .ok());
  ASSERT_TRUE(bte::data::ReleaseSnapshotReader::openExact(root_ / "Data",
                                                          value.dataSelection)
                  .ok());
  auto store =
      bte::results::ResultStore::open(root_ / "ArchivedStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
}

TEST_F(ResultStoreFixture, beginReadsOnlySelectedSegments) {
  auto value = descriptor();
  ASSERT_EQ(value.dataSelection.spans.size(), 2U);
  const auto unselected = value.dataSelection.spans.front().segmentId;
  value.dataSelection.spans.erase(value.dataSelection.spans.begin());
  auto store =
      bte::results::ResultStore::open(root_ / "SelectedStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  bte::data::testing::resetSnapshotSegmentReadCount();
  auto writer = store.value()->begin(value);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  EXPECT_EQ(bte::data::testing::snapshotSegmentReadCount(), 2U);
  ASSERT_TRUE(std::filesystem::remove(root_ / "Data" / "Segments" /
                                      (unselected + ".btedata")));
  auto another = store.value()->begin(value);
  ASSERT_TRUE(another.ok()) << another.error().message;
}

TEST_F(ResultStoreFixture,
       descriptorAcceptsSelectionBeginningAtLaterManifestSegment) {
  auto store =
      bte::results::ResultStore::open(root_ / "LaterStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto later = descriptor();
  ASSERT_GT(later.dataSelection.spans.size(), 1U);
  later.dataSelection.spans.erase(later.dataSelection.spans.begin());
  ASSERT_EQ(later.dataSelection.spans.front().segmentOrdinal, 1U);

  auto writer = store.value()->begin(later);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
}

TEST_F(ResultStoreFixture,
       beginRejectsStructurallyValidSelectionThatDoesNotMatchSnapshotRows) {
  auto store =
      bte::results::ResultStore::open(root_ / "ExactStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto mismatched = descriptor();
  ++mismatched.dataSelection.spans.front().firstRow;

  const auto writer = store.value()->begin(mismatched);

  ASSERT_FALSE(writer.ok());
  EXPECT_EQ(writer.error().code, bte::core::ErrorCode::dataSnapshotUnavailable);
  EXPECT_TRUE(std::filesystem::is_empty(root_ / "ExactStore" / "Staging"));
}

TEST_F(ResultStoreFixture, writerRejectsEmptyOutOfOrderAndPostFinalizeWrites) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  EXPECT_FALSE(writer.value()->append({}).ok());

  auto missingSymbol = records();
  missingSymbol.front().symbol.clear();
  EXPECT_FALSE(writer.value()->append(missingSymbol).ok());
  auto decreasing = records();
  decreasing[1].timestamp = timestamp("2023-12-31 23:00:00+00:00");
  EXPECT_FALSE(writer.value()->append(decreasing).ok());

  ASSERT_TRUE(writer.value()->append(records()).ok());
  EXPECT_FALSE(writer.value()
                   ->finalizeAndPromote(bte::results::RunStatus::completed, {})
                   .ok());
  EXPECT_FALSE(writer.value()
                   ->finalizeAndPromote(
                       bte::results::RunStatus::failed,
                       {.finalEquityMicrodollars = 1, .pnlMicrodollars = 1})
                   .ok());
  ASSERT_TRUE(
      writer.value()
          ->finalizeAndPromote(bte::results::RunStatus::completed,
                               {.finalEquityMicrodollars = 100'009'900'000,
                                .pnlMicrodollars = 9'900})
          .ok());
  EXPECT_FALSE(writer.value()->append(records()).ok());
  EXPECT_FALSE(writer.value()
                   ->finalizeAndPromote(bte::results::RunStatus::failed, {})
                   .ok());
}

TEST_F(ResultStoreFixture,
       writerRejectsInvalidCanonicalEnumsSymbolsRangesAndPayloads) {
  auto store =
      bte::results::ResultStore::open(root_ / "ValidatedStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto valid = bte::results::CanonicalRecord{
      .timestamp = timestamp("2024-01-01 23:00:00+00:00"),
      .symbol = "SYN",
      .family = bte::results::RecordFamily::log,
      .text = "valid diagnostic",
  };
  std::vector<bte::results::CanonicalRecord> invalid;
  auto add = [&](const auto &mutate) {
    auto candidate = valid;
    mutate(candidate);
    invalid.push_back(std::move(candidate));
  };
  add([](auto &record) {
    record.family = static_cast<bte::results::RecordFamily>(99);
  });
  add([](auto &record) {
    record.side = static_cast<bte::results::OrderSide>(99);
  });
  add([](auto &record) { record.symbol = "OTHER"; });
  add([&](auto &record) {
    record.timestamp = timestamp("2024-01-02 01:00:00+00:00");
  });
  add([](auto &record) {
    record.family = bte::results::RecordFamily::fill;
    record.text.clear();
  });
  add([](auto &record) {
    record.family = bte::results::RecordFamily::portfolio;
    record.text.clear();
  });
  add([](auto &record) {
    record.family = bte::results::RecordFamily::order;
    record.text.clear();
  });
  add([](auto &record) {
    record.family = bte::results::RecordFamily::cost;
    record.text.clear();
  });
  add([](auto &record) { record.side = bte::results::OrderSide::buy; });
  for (const auto &record : invalid) {
    const auto appended = writer.value()->append({record});
    ASSERT_FALSE(appended.ok());
    EXPECT_EQ(appended.error().code, bte::core::ErrorCode::invalidArgument);
  }
  ASSERT_TRUE(writer.value()->append({valid}).ok());

  const auto invalidStatus = writer.value()->finalizeAndPromote(
      static_cast<bte::results::RunStatus>(99), {});
  ASSERT_FALSE(invalidStatus.ok());
  EXPECT_EQ(invalidStatus.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST_F(ResultStoreFixture, persistedSchemaAndCanonicalMutationsFailClosed) {
  const auto makeResult = [&](const std::filesystem::path &storeRoot) {
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    EXPECT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(descriptor());
    EXPECT_TRUE(writer.ok()) << writer.error().message;
    EXPECT_TRUE(writer.value()->append(records()).ok());
    auto finalized = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    EXPECT_TRUE(finalized.ok()) << finalized.error().message;
    return std::pair{std::move(store).value(), finalized.value().resultId};
  };

  const std::vector<std::string> mutations{
      "UPDATE result_meta SET schema_version=99",
      "UPDATE result_meta SET numeric_policy='float'",
      "UPDATE result_meta SET aggregation_policy='local-day'",
      "UPDATE result_meta SET result_id='invalid'",
      "UPDATE result_meta SET canonical_hash='invalid'",
      "UPDATE result_meta SET status=0",
      "UPDATE result_capabilities SET orders=2",
      "UPDATE result_capabilities SET orders=0",
      "INSERT INTO result_capabilities SELECT * FROM result_capabilities",
      "DELETE FROM run_configuration",
      "DELETE FROM data_selection",
      "UPDATE data_spans SET row_count=0",
      "UPDATE canonical_records SET sequence=7 WHERE sequence=1",
      "UPDATE canonical_records SET timestamp_ms=0 WHERE sequence=1",
      "UPDATE canonical_records SET family=0,side=0,quantity=NULL WHERE "
      "sequence=0",
      "UPDATE canonical_records SET pnl=123 WHERE sequence=2",
      "UPDATE summary SET pnl=pnl+1",
  };
  for (std::size_t index = 0; index < mutations.size(); ++index) {
    const auto storeRoot = root_ / ("Mutation" + std::to_string(index));
    auto [store, resultId] = makeResult(storeRoot);
    const auto resultPath = storeRoot / "Results" / (resultId + ".bteresult");
    executeSql(resultPath, mutations[index]);
    const auto opened = store->openResult(resultId);
    EXPECT_FALSE(opened.ok()) << mutations[index];
    EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch)
        << mutations[index];
  }
}

TEST_F(ResultStoreFixture,
       missingPersistedTablesAndImmutableDataReturnStructuredFailures) {
  const std::vector<std::string> mutations{
      "DROP TABLE data_spans",
      "DROP TABLE result_capabilities",
      "DROP TABLE canonical_records",
      "DROP TABLE summary",
  };
  for (std::size_t index = 0; index < mutations.size(); ++index) {
    const auto storeRoot = root_ / ("MissingTable" + std::to_string(index));
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    ASSERT_TRUE(writer.value()->append(records()).ok());
    const auto finalized = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    ASSERT_TRUE(finalized.ok());
    const auto path =
        storeRoot / "Results" / (finalized.value().resultId + ".bteresult");
    executeSql(path, mutations[index]);
    const auto opened = store.value()->openResult(finalized.value().resultId);
    EXPECT_FALSE(opened.ok()) << mutations[index];
    EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch)
        << mutations[index];
  }

  auto store =
      bte::results::ResultStore::open(root_ / "MissingData", root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  std::filesystem::remove_all(root_ / "Data" / "Snapshots" /
                              selection_.snapshotId);
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::dataSnapshotUnavailable);
}

TEST_F(ResultStoreFixture, beginAppendFinalizePromoteListsAndOpensResult) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const auto resultId = writer.value()->resultId();
  ASSERT_EQ(resultId.size(), 32);
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  EXPECT_EQ(finalized.value().resultId, resultId);
  EXPECT_EQ(finalized.value().canonicalResultHash.size(), 64);
  EXPECT_TRUE(std::filesystem::exists(root_ / "ResultsStore" / "Results" /
                                      (resultId + ".bteresult")));

  auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1);
  EXPECT_EQ(listed.value().front().resultId, resultId);
  EXPECT_TRUE(listed.value().front().available);

  auto opened = store.value()->openResult(resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().records, records());
  EXPECT_EQ(opened.value().descriptor.dataSelection, selection_);
}

TEST_F(ResultStoreFixture,
       terminalRecordingRemainsDraftUntilExplicitPublication) {
  const auto storeRoot = root_ / "ExplicitPublication";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto resultId = writer.value()->resultId();
  ASSERT_TRUE(writer.value()->append(records()).ok());

  const auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 11'000'000, .pnlMicrodollars = 1'000'000});

  ASSERT_TRUE(finalized.ok());
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok());
  EXPECT_TRUE(listed.value().empty());
  EXPECT_TRUE(std::filesystem::exists(storeRoot / "Drafts" /
                                      (resultId + ".bteresult")));
  EXPECT_FALSE(std::filesystem::exists(storeRoot / "Results" /
                                       (resultId + ".bteresult")));

  const auto drafts = store.value()->listDrafts();
  ASSERT_TRUE(drafts.ok());
  ASSERT_EQ(drafts.value().size(), 1U);
  EXPECT_EQ(drafts.value().front().resultId, resultId);
  EXPECT_EQ(drafts.value().front().status, bte::results::RunStatus::completed);
  EXPECT_TRUE(drafts.value().front().available);
}

TEST_F(ResultStoreFixture, openingStoreDoesNotRecoverAnActiveWriter) {
  const auto storeRoot = root_ / "ActiveWriter";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto resultId = writer.value()->resultId();
  ASSERT_TRUE(writer.value()->append(records()).ok());

  auto observer = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(observer.ok()) << observer.error().message;
  auto drafts = observer.value()->listDrafts();
  ASSERT_TRUE(drafts.ok()) << drafts.error().message;
  EXPECT_TRUE(drafts.value().empty());
  EXPECT_TRUE(std::filesystem::exists(storeRoot / "Staging" /
                                      (resultId + ".bteresult")));

  auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 11'000'000, .pnlMicrodollars = 1'000'000});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  drafts = observer.value()->listDrafts();
  ASSERT_TRUE(drafts.ok());
  ASSERT_EQ(drafts.value().size(), 1U);
  EXPECT_EQ(drafts.value().front().resultId, resultId);
}

TEST_F(ResultStoreFixture,
       explicitDraftDiscardRemovesOnlyDraftAndReleasesRetention) {
  const auto storeRoot = root_ / "ExplicitDiscard";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto resultId = writer.value()->resultId();
  ASSERT_TRUE(writer.value()->append(records()).ok());
  ASSERT_TRUE(writer.value()
                  ->finalizeDraft(bte::results::RunStatus::completed,
                                  {.finalEquityMicrodollars = 11'000'000,
                                   .pnlMicrodollars = 1'000'000})
                  .ok());

  const auto discarded = store.value()->discardDraft(resultId);

  ASSERT_TRUE(discarded.ok()) << discarded.error().message;
  EXPECT_FALSE(std::filesystem::exists(storeRoot / "Drafts" /
                                       (resultId + ".bteresult")));
  const auto drafts = store.value()->listDrafts();
  ASSERT_TRUE(drafts.ok());
  EXPECT_TRUE(drafts.value().empty());
  const auto published = store.value()->publishDraft(resultId);
  ASSERT_FALSE(published.ok());
  EXPECT_EQ(published.error().code, bte::core::ErrorCode::notFound);

  for (const auto &span : selection_.spans) {
    const auto segmentPredicate = "segment_id = '" + span.segmentId + "'";
    EXPECT_EQ(
        queryInteger(
            root_ / "Data" / "References.sqlite3",
            "SELECT COUNT(*) FROM segment_references WHERE result_id = '" +
                resultId + "' AND " + segmentPredicate),
        0);
    EXPECT_EQ(queryInteger(root_ / "Data" / "References.sqlite3",
                           "SELECT COUNT(*) FROM segment_references WHERE "
                           "result_id = 'snapshot-" +
                               selection_.snapshotId + "' AND " +
                               segmentPredicate),
              1);
  }
}

TEST_F(ResultStoreFixture,
       explicitPublicationIsIdempotentAndPreservesDraftIdentity) {
  const auto storeRoot = root_ / "IdempotentPublication";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto resultId = writer.value()->resultId();
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto draft = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 11'000'000, .pnlMicrodollars = 1'000'000});
  ASSERT_TRUE(draft.ok());

  const auto first = store.value()->publishDraft(resultId);
  const auto second = store.value()->publishDraft(resultId);

  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  EXPECT_EQ(first.value().resultId, resultId);
  EXPECT_EQ(first.value().canonicalResultHash,
            draft.value().canonicalResultHash);
  EXPECT_EQ(second.value().resultId, first.value().resultId);
  EXPECT_EQ(second.value().canonicalResultHash,
            first.value().canonicalResultHash);
  EXPECT_FALSE(std::filesystem::exists(storeRoot / "Drafts" /
                                       (resultId + ".bteresult")));
  EXPECT_TRUE(std::filesystem::exists(storeRoot / "Results" /
                                      (resultId + ".bteresult")));
  const auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 1U);
  EXPECT_EQ(listed.value().front().resultId, resultId);
}

TEST_F(ResultStoreFixture,
       failedExplicitPublicationKeepsDraftRetryableAndCatalogHidden) {
  for (const auto point : {
           bte::results::testing::FailurePoint::catalogVisibility,
           bte::results::testing::FailurePoint::promotion,
       }) {
    const auto storeRoot = root_ / ("RetryablePublication-" +
                                    std::to_string(static_cast<int>(point)));
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    const auto resultId = writer.value()->resultId();
    ASSERT_TRUE(writer.value()->append(records()).ok());
    ASSERT_TRUE(writer.value()
                    ->finalizeDraft(bte::results::RunStatus::completed,
                                    {.finalEquityMicrodollars = 11'000'000,
                                     .pnlMicrodollars = 1'000'000})
                    .ok());

    bte::results::testing::failNext(point);
    const auto failed = store.value()->publishDraft(resultId);
    bte::results::testing::clearFailure();

    ASSERT_FALSE(failed.ok());
    EXPECT_TRUE(std::filesystem::exists(storeRoot / "Drafts" /
                                        (resultId + ".bteresult")));
    const auto hidden = store.value()->list();
    ASSERT_TRUE(hidden.ok());
    EXPECT_TRUE(hidden.value().empty());
    const auto retried = store.value()->publishDraft(resultId);
    ASSERT_TRUE(retried.ok()) << retried.error().message;
    EXPECT_EQ(retried.value().resultId, resultId);
  }
}

TEST_F(ResultStoreFixture,
       identicalFunctionalRunsHaveDistinctIdsAndEqualCanonicalHashes) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  std::vector<bte::results::FinalizedResult> finalized;
  for (int run = 0; run < 2; ++run) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->append(records()).ok());
    auto result = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    ASSERT_TRUE(result.ok()) << result.error().message;
    finalized.push_back(std::move(result).value());
  }
  EXPECT_NE(finalized[0].resultId, finalized[1].resultId);
  EXPECT_EQ(finalized[0].canonicalResultHash, finalized[1].canonicalResultHash);
}

TEST_F(ResultStoreFixture,
       canonicalHashIgnoresSaveMetadataPathPageLayoutAndCatalogOrder) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto original = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(original.ok()) << original.error().message;
  const auto originalPath = root_ / "ResultsStore" / "Results" /
                            (original.value().resultId + ".bteresult");
  executeSql(originalPath, "UPDATE result_meta SET saved_utc_ms=10");

  auto unrelatedDescriptor = descriptor();
  unrelatedDescriptor.strategyId = "unrelated";
  auto unrelatedWriter = store.value()->begin(unrelatedDescriptor);
  ASSERT_TRUE(unrelatedWriter.ok()) << unrelatedWriter.error().message;
  ASSERT_TRUE(unrelatedWriter.value()->append(records()).ok());
  const auto unrelated = unrelatedWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(unrelated.ok()) << unrelated.error().message;
  ASSERT_NE(unrelated.value().canonicalResultHash,
            original.value().canonicalResultHash);
  const auto unrelatedPath = root_ / "ResultsStore" / "Results" /
                             (unrelated.value().resultId + ".bteresult");
  executeSql(unrelatedPath, "UPDATE result_meta SET saved_utc_ms=20");

  const auto relocatedDirectory = root_ / "Elsewhere" / "Nested";
  std::filesystem::create_directories(relocatedDirectory);
  const auto relocated = relocatedDirectory / "renamed-result.sqlite";
  ASSERT_NE(queryInteger(originalPath, "PRAGMA page_size"), 8'192);
  ASSERT_TRUE(std::filesystem::copy_file(originalPath, relocated));
  executeSql(relocated,
             "PRAGMA journal_mode=DELETE; PRAGMA page_size=8192; VACUUM; "
             "UPDATE result_meta SET created_utc_ms=17,saved_utc_ms=23");
  ASSERT_EQ(queryInteger(relocated, "PRAGMA page_size"), 8'192);
  ASSERT_EQ(
      queryInteger(relocated, "SELECT saved_utc_ms FROM result_meta LIMIT 1"),
      23);

  const auto imported = store.value()->importResult(relocated);
  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_EQ(imported.value().canonicalResultHash,
            original.value().canonicalResultHash);
  const auto importedPath = root_ / "ResultsStore" / "Results" /
                            (imported.value().resultId + ".bteresult");
  executeSql(importedPath, "UPDATE result_meta SET saved_utc_ms=30");
  auto opened = store.value()->openResult(imported.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().descriptor, descriptor());
  EXPECT_EQ(opened.value().records, records());

  const auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok()) << catalog.error().message;
  ASSERT_EQ(catalog.value().size(), 3);
  EXPECT_EQ(catalog.value()[0].resultId, imported.value().resultId);
  EXPECT_EQ(catalog.value()[0].savedUtcMillis, 30);
  EXPECT_EQ(catalog.value()[1].resultId, unrelated.value().resultId);
  EXPECT_EQ(catalog.value()[1].savedUtcMillis, 20);
  EXPECT_EQ(catalog.value()[2].resultId, original.value().resultId);
  EXPECT_EQ(catalog.value()[2].savedUtcMillis, 10);
  const auto matchingHashes =
      std::ranges::count_if(catalog.value(), [&](const auto &summary) {
        return summary.canonicalResultHash ==
               original.value().canonicalResultHash;
      });
  EXPECT_EQ(matchingHashes, 2);
  EXPECT_EQ(catalog.value()[0].canonicalResultHash,
            catalog.value()[2].canonicalResultHash);
}

TEST_F(ResultStoreFixture,
       allocatorCollisionsRetryWithoutOverwritingBeginOrImportArtifacts) {
  constexpr auto forcedId =
      std::string_view{"11111111111111111111111111111111"};
  bte::results::testing::forceNextResultId(std::string{forcedId});
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto originalWriter = store.value()->begin(descriptor());
  ASSERT_TRUE(originalWriter.ok()) << originalWriter.error().message;
  ASSERT_EQ(originalWriter.value()->resultId(), forcedId);
  ASSERT_TRUE(originalWriter.value()->append(records()).ok());
  const auto original = originalWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(original.ok()) << original.error().message;
  const auto originalPath = root_ / "ResultsStore" / "Results" /
                            (original.value().resultId + ".bteresult");

  bte::results::testing::forceNextResultId(std::string{forcedId});
  auto retryWriter = store.value()->begin(descriptor());
  ASSERT_TRUE(retryWriter.ok()) << retryWriter.error().message;
  EXPECT_NE(retryWriter.value()->resultId(), forcedId);
  ASSERT_TRUE(retryWriter.value()->append(records()).ok());
  const auto retry = retryWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(retry.ok()) << retry.error().message;

  bte::results::testing::forceNextResultId(std::string{forcedId});
  const auto imported = store.value()->importResult(originalPath);
  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_NE(imported.value().resultId, forcedId);
  EXPECT_EQ(imported.value().canonicalResultHash,
            original.value().canonicalResultHash);

  const auto reopenedOriginal =
      store.value()->openResult(std::string{forcedId});
  ASSERT_TRUE(reopenedOriginal.ok()) << reopenedOriginal.error().message;
  EXPECT_EQ(reopenedOriginal.value().records, records());
  EXPECT_EQ(reopenedOriginal.value().canonicalResultHash,
            original.value().canonicalResultHash);
}

TEST_F(ResultStoreFixture, allocatorSkipsQuarantinedIdentityForBeginAndImport) {
  constexpr auto forcedId =
      std::string_view{"22222222222222222222222222222222"};
  auto sourceStore =
      bte::results::ResultStore::open(root_ / "SourceStore", root_ / "Data");
  ASSERT_TRUE(sourceStore.ok());
  auto sourceWriter = sourceStore.value()->begin(descriptor());
  ASSERT_TRUE(sourceWriter.ok());
  ASSERT_TRUE(sourceWriter.value()->append(records()).ok());
  auto source = sourceWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(source.ok());
  const auto sourcePath = root_ / "SourceStore" / "Results" /
                          (source.value().resultId + ".bteresult");

  const auto destinationRoot = root_ / "DestinationStore";
  const auto quarantinedPath =
      destinationRoot / "Quarantine" / (std::string{forcedId} + ".bteresult");
  std::filesystem::create_directories(quarantinedPath.parent_path());
  {
    std::ofstream quarantined{quarantinedPath};
    quarantined << "quarantined artifact";
  }

  auto destination =
      bte::results::ResultStore::open(destinationRoot, root_ / "Data");
  ASSERT_TRUE(destination.ok());
  bte::results::testing::forceNextResultId(std::string{forcedId});
  auto writer = destination.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  EXPECT_NE(writer.value()->resultId(), forcedId);

  bte::results::testing::forceNextResultId(std::string{forcedId});
  auto imported = destination.value()->importResult(sourcePath);
  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_NE(imported.value().resultId, forcedId);
  std::ifstream quarantined{quarantinedPath};
  std::string content;
  std::getline(quarantined, content);
  EXPECT_EQ(content, "quarantined artifact");
}

TEST_F(ResultStoreFixture,
       multiSymbolAndDiagnosticResultsRoundTripNullSummaryAndTerminalReason) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto multiSymbol = descriptor();
  multiSymbol.universe.push_back("ZZZ");
  auto writer = store.value()->begin(multiSymbol);
  ASSERT_TRUE(writer.ok());
  auto recordBatch = records();
  EXPECT_NE(recordBatch.front(), recordBatch.back());
  ASSERT_TRUE(writer.value()->append(recordBatch).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "strategy protocol failed");
  ASSERT_TRUE(finalized.ok());
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok());
  EXPECT_EQ(opened.value().descriptor.universe,
            (std::vector<std::string>{"SYN", "ZZZ"}));
  EXPECT_EQ(opened.value().terminalReason, "strategy protocol failed");
  EXPECT_FALSE(opened.value().summary.finalEquityMicrodollars.has_value());
  EXPECT_FALSE(opened.value().summary.pnlMicrodollars.has_value());
}

TEST_F(ResultStoreFixture, rejectsNonContiguousRecordsAndInvalidTerminalState) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  auto invalidRecords = records();
  invalidRecords[1].sequence = 7;
  const auto rejected = writer.value()->append(invalidRecords);
  ASSERT_FALSE(rejected.ok());
  EXPECT_EQ(rejected.error().code, bte::core::ErrorCode::invalidArgument);

  const auto invalidStatus =
      writer.value()->finalizeAndPromote(bte::results::RunStatus::running, {});
  ASSERT_FALSE(invalidStatus.ok());
  EXPECT_EQ(invalidStatus.error().code, bte::core::ErrorCode::invalidArgument);
}

TEST_F(ResultStoreFixture, appendBatchPreparesReusableStatementOnlyOnce) {
  using bte::results::testing::FailurePoint;
  auto store =
      bte::results::ResultStore::open(root_ / "PrepareReuse", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;

  bte::results::testing::failAfter(FailurePoint::statementPreparation, 1);
  const auto appended = writer.value()->append(records());
  const auto preparationFailureRemainsPending =
      bte::results::testing::failurePending();
  bte::results::testing::clearFailure();

  ASSERT_TRUE(appended.ok()) << appended.error().message;
  EXPECT_TRUE(preparationFailureRemainsPending);
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().records, records());
}

TEST_F(ResultStoreFixture,
       recordAppendTimingHooksResetAndReportEachAppendStage) {
  auto store = bte::results::ResultStore::open(root_ / "AppendTimingHooks",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;

  bte::results::testing::resetRecordAppendTimings();
  EXPECT_EQ(
      bte::results::testing::recordStatementPrepareNanosecondsForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::recordBatchWriteNanosecondsForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::recordDurableCommitNanosecondsForTesting(),
            0U);

  const auto appended = writer.value()->append(records());
  ASSERT_TRUE(appended.ok()) << appended.error().message;
  EXPECT_GT(
      bte::results::testing::recordStatementPrepareNanosecondsForTesting(), 0U);
  EXPECT_GT(bte::results::testing::recordBatchWriteNanosecondsForTesting(), 0U);
  EXPECT_GT(bte::results::testing::recordDurableCommitNanosecondsForTesting(),
            0U);

  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().records, records());

  bte::results::testing::resetRecordAppendTimings();
  EXPECT_EQ(
      bte::results::testing::recordStatementPrepareNanosecondsForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::recordBatchWriteNanosecondsForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::recordDurableCommitNanosecondsForTesting(),
            0U);
}

TEST_F(ResultStoreFixture,
       largeCanonicalBatchPreservesRecordsAndReportsAppendThroughput) {
  constexpr std::size_t recordCount = 20'000;
  const auto eventTimestamp = timestamp("2024-01-01 23:00:00+00:00");
  std::vector<bte::results::CanonicalRecord> batch;
  batch.reserve(recordCount);
  for (std::size_t index = 0; index < recordCount; ++index) {
    batch.push_back({
        .sequence = static_cast<std::uint64_t>(index),
        .timestamp = eventTimestamp,
        .symbol = "SYN",
        .family = bte::results::RecordFamily::portfolio,
        .cashMicrodollars = 100'000'000,
        .marketValueMicrodollars = 0,
        .equityMicrodollars = 100'000'000,
        .pnlMicrodollars = 0,
        .positionShares = 0,
    });
  }

  auto store =
      bte::results::ResultStore::open(root_ / "LargeAppend", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  const auto appendStarted = std::chrono::steady_clock::now();
  const auto appended = writer.value()->append(batch);
  const auto appendMicros =
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - appendStarted)
          .count();
  ASSERT_TRUE(appended.ok()) << appended.error().message;
  RecordProperty("appendRecordCount", recordCount);
  RecordProperty("appendMicroseconds", appendMicros);
  RecordProperty("appendRecordsPerSecond",
                 static_cast<std::int64_t>(recordCount) * 1'000'000 /
                     std::max<std::int64_t>(1, appendMicros));

  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::failed, {}, "throughput fixture");
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().records, batch);
}

TEST_F(ResultStoreFixture,
       releaseAppendReportsPrepareWriteAndDurableCommitAtScale) {
#if !defined(NDEBUG)
  GTEST_SKIP() << "P05 performance sampling runs in the Release profile";
#else
  constexpr auto warmupCount = 2;
  constexpr auto measuredCount = 20;
  RecordProperty("appendWarmupCount", warmupCount);
  RecordProperty("appendMeasuredSampleCount", measuredCount);
  const std::array<std::size_t, 3> recordCounts{1'000, 10'000, 31'000};
  const auto eventTimestamp = timestamp("2024-01-01 23:00:00+00:00");
  auto store = bte::results::ResultStore::open(
      root_ / "AppendStageMeasurements", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto nearestRank = [](std::vector<std::uint64_t> samples,
                              const std::size_t rank) {
    std::ranges::sort(samples);
    return samples.at(rank - 1U);
  };
  const auto rawSamples = [](const std::vector<std::uint64_t> &samples) {
    auto raw = std::string{};
    for (const auto sample : samples) {
      if (!raw.empty()) {
        raw.append(",");
      }
      raw.append(std::to_string(sample));
    }
    return raw;
  };

  for (const auto recordCount : recordCounts) {
    std::vector<bte::results::CanonicalRecord> batch;
    batch.reserve(recordCount);
    for (std::size_t index = 0; index < recordCount; ++index) {
      batch.push_back({
          .sequence = static_cast<std::uint64_t>(index),
          .timestamp = eventTimestamp,
          .symbol = "SYN",
          .family = bte::results::RecordFamily::portfolio,
          .cashMicrodollars = 100'000'000,
          .marketValueMicrodollars = 0,
          .equityMicrodollars = 100'000'000,
          .pnlMicrodollars = 0,
          .positionShares = 0,
      });
    }

    std::vector<std::uint64_t> prepareNanoseconds;
    std::vector<std::uint64_t> rowWriteNanoseconds;
    std::vector<std::uint64_t> durableCommitNanoseconds;
    std::vector<std::uint64_t> appendTotalNanoseconds;
    prepareNanoseconds.reserve(measuredCount);
    rowWriteNanoseconds.reserve(measuredCount);
    durableCommitNanoseconds.reserve(measuredCount);
    appendTotalNanoseconds.reserve(measuredCount);
    for (auto sample = 0; sample < warmupCount + measuredCount; ++sample) {
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok()) << writer.error().message;
      bte::results::testing::resetRecordAppendTimings();
      const auto started = std::chrono::steady_clock::now();
      const auto appended = writer.value()->append(batch);
      const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                               std::chrono::steady_clock::now() - started)
                               .count();
      ASSERT_TRUE(appended.ok()) << appended.error().message;
      if (sample >= warmupCount) {
        prepareNanoseconds.push_back(
            bte::results::testing::
                recordStatementPrepareNanosecondsForTesting());
        rowWriteNanoseconds.push_back(
            bte::results::testing::recordBatchWriteNanosecondsForTesting());
        durableCommitNanoseconds.push_back(
            bte::results::testing::recordDurableCommitNanosecondsForTesting());
        appendTotalNanoseconds.push_back(static_cast<std::uint64_t>(elapsed));
      }
    }

    const auto prefix = "records" + std::to_string(recordCount);
    const auto recordStage = [&nearestRank, &rawSamples, &prefix](
                                 const std::string &stage,
                                 const std::vector<std::uint64_t> &samples) {
      RecordProperty(prefix + stage + "P50Nanoseconds",
                     nearestRank(samples, 10U));
      RecordProperty(prefix + stage + "P95Nanoseconds",
                     nearestRank(samples, 19U));
      RecordProperty(prefix + stage + "RawNanoseconds", rawSamples(samples));
    };
    recordStage("Prepare", prepareNanoseconds);
    recordStage("RowBindStepReset", rowWriteNanoseconds);
    recordStage("DurableCommit", durableCommitNanoseconds);
    recordStage("AppendTotal", appendTotalNanoseconds);

    std::vector<std::string> canonicalHashes;
    for (auto repeat = 0; repeat < 2; ++repeat) {
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok()) << writer.error().message;
      ASSERT_TRUE(writer.value()->append(batch).ok());
      const auto finalized = writer.value()->finalizeAndPromote(
          bte::results::RunStatus::failed, {}, "P05 deterministic fixture");
      ASSERT_TRUE(finalized.ok()) << finalized.error().message;
      const auto opened = store.value()->openResult(finalized.value().resultId);
      ASSERT_TRUE(opened.ok()) << opened.error().message;
      ASSERT_EQ(opened.value().records, batch);
      canonicalHashes.push_back(opened.value().canonicalResultHash);
    }
    ASSERT_EQ(canonicalHashes.size(), 2U);
    EXPECT_EQ(canonicalHashes[0], canonicalHashes[1]);
    RecordProperty(prefix + "CanonicalHash", canonicalHashes.front());
  }
#endif
}

TEST_F(ResultStoreFixture,
       trashRestoreAndPurgeManageCatalogAndSegmentLifetime) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok()) << catalog.error().message;
  ASSERT_EQ(catalog.value().size(), 1U);

  const auto summaryIndexPath = root_ / "ResultsStore" / "Catalog.sqlite3";
  ASSERT_EQ(queryInteger(summaryIndexPath,
                         "SELECT COUNT(*) FROM validated_artifacts WHERE "
                         "result_id='" +
                             finalized.value().resultId + "'"),
            1);

  ASSERT_TRUE(store.value()->moveToTrash(finalized.value().resultId).ok());
  EXPECT_EQ(queryInteger(summaryIndexPath,
                         "SELECT COUNT(*) FROM validated_artifacts WHERE "
                         "result_id='" +
                             finalized.value().resultId + "'"),
            0);
  EXPECT_TRUE(
      std::filesystem::exists(root_ / "ResultsStore" / "Trash" /
                              (finalized.value().resultId + ".bteresult")));
  auto normalCatalog = store.value()->list();
  ASSERT_TRUE(normalCatalog.ok());
  EXPECT_TRUE(normalCatalog.value().empty());

  ASSERT_TRUE(store.value()->restore(finalized.value().resultId).ok());
  ASSERT_TRUE(store.value()->moveToTrash(finalized.value().resultId).ok());
  ASSERT_TRUE(store.value()->purge(finalized.value().resultId).ok());
  EXPECT_EQ(queryInteger(summaryIndexPath,
                         "SELECT COUNT(*) FROM validated_artifacts WHERE "
                         "result_id='" +
                             finalized.value().resultId + "'"),
            0);
  EXPECT_FALSE(
      std::filesystem::exists(root_ / "ResultsStore" / "Trash" /
                              (finalized.value().resultId + ".bteresult")));
  for (const auto &span : selection_.spans) {
    EXPECT_TRUE(std::filesystem::exists(root_ / "Data" / "Segments" /
                                        (span.segmentId + ".btedata")));
    EXPECT_EQ(
        queryInteger(
            root_ / "Data" / "References.sqlite3",
            "SELECT COUNT(*) FROM segment_references WHERE result_id = '" +
                finalized.value().resultId + "' AND segment_id = '" +
                span.segmentId + "'"),
        0);
  }
  ASSERT_TRUE(
      bte::data::removeReleaseSnapshot(root_ / "Data", selection_.snapshotId)
          .ok());
  for (const auto &span : selection_.spans) {
    EXPECT_FALSE(std::filesystem::exists(root_ / "Data" / "Segments" /
                                         (span.segmentId + ".btedata")));
    EXPECT_TRUE(std::filesystem::exists(root_ / "Data" / "Trash" / "Segments" /
                                        (span.segmentId + ".btedata")));
  }
}

TEST_F(ResultStoreFixture,
       purgingOneResultKeepsDisjointResultSpansInSameSnapshotOpenable) {
  auto reader = bte::data::ReleaseSnapshotReader::open(root_ / "Data",
                                                       selection_.snapshotId);
  ASSERT_TRUE(reader.ok()) << reader.error().message;
  const auto firstRange = bte::core::DateRange{
      .start = timestamp("2024-01-01 00:00:00+00:00"),
      .end = timestamp("2024-01-02 00:00:00+00:00"),
  };
  const auto secondRange = bte::core::DateRange{
      .start = timestamp("2024-01-02 00:00:00+00:00"),
      .end = timestamp("2024-01-03 00:00:00+00:00"),
  };
  auto firstSelection = reader.value()->select({
      .symbols = {"SYN"},
      .range = firstRange,
      .timeframe = "ohlcv-1h",
  });
  auto secondSelection = reader.value()->select({
      .symbols = {"SYN"},
      .range = secondRange,
      .timeframe = "ohlcv-1h",
  });
  ASSERT_TRUE(firstSelection.ok()) << firstSelection.error().message;
  ASSERT_TRUE(secondSelection.ok()) << secondSelection.error().message;
  ASSERT_EQ(firstSelection.value().bars.size(), 1U);
  ASSERT_EQ(secondSelection.value().bars.size(), 1U);
  ASSERT_EQ(firstSelection.value().identity.spans.size(), 1U);
  ASSERT_EQ(secondSelection.value().identity.spans.size(), 1U);
  EXPECT_EQ(firstSelection.value().identity.snapshotId,
            secondSelection.value().identity.snapshotId);
  EXPECT_NE(firstSelection.value().identity.spans.front().segmentId,
            secondSelection.value().identity.spans.front().segmentId);

  auto firstDescriptor = descriptor();
  firstDescriptor.range = firstRange;
  firstDescriptor.dataSelection = firstSelection.value().identity;
  auto secondDescriptor = descriptor();
  secondDescriptor.range = secondRange;
  secondDescriptor.dataSelection = secondSelection.value().identity;

  const auto sourceRecords = records();
  const std::vector firstRecords{sourceRecords.front()};
  auto secondRecords = std::vector{sourceRecords.at(1), sourceRecords.at(2)};
  secondRecords.at(0).sequence = 0;
  secondRecords.at(1).sequence = 1;

  auto store = bte::results::ResultStore::open(
      root_ / "DisjointSnapshotResults", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto firstWriter = store.value()->begin(firstDescriptor);
  ASSERT_TRUE(firstWriter.ok()) << firstWriter.error().message;
  ASSERT_TRUE(firstWriter.value()->append(firstRecords).ok());
  const auto firstResult = firstWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0});
  ASSERT_TRUE(firstResult.ok()) << firstResult.error().message;

  auto secondWriter = store.value()->begin(secondDescriptor);
  ASSERT_TRUE(secondWriter.ok()) << secondWriter.error().message;
  ASSERT_TRUE(secondWriter.value()->append(secondRecords).ok());
  const auto secondResult = secondWriter.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0});
  ASSERT_TRUE(secondResult.ok()) << secondResult.error().message;

  const auto beforePurge =
      store.value()->openResultWithData(secondResult.value().resultId);
  ASSERT_TRUE(beforePurge.ok()) << beforePurge.error().message;
  EXPECT_EQ(beforePurge.value().result.canonicalResultHash,
            secondResult.value().canonicalResultHash);
  EXPECT_EQ(beforePurge.value().result.records, secondRecords);
  EXPECT_EQ(beforePurge.value().selection.bars, secondSelection.value().bars);
  EXPECT_EQ(beforePurge.value().selection.identity.spans,
            secondSelection.value().identity.spans);

  auto liveWriterResult = store.value()->begin(secondDescriptor);
  ASSERT_TRUE(liveWriterResult.ok()) << liveWriterResult.error().message;
  auto liveWriter = std::move(liveWriterResult).value();
  ASSERT_TRUE(liveWriter->append(secondRecords).ok());
  const auto liveWriterId = liveWriter->resultId();
  const auto liveWriterStaging = root_ / "DisjointSnapshotResults" / "Staging" /
                                 (liveWriterId + ".bteresult");

  const auto activeSnapshotBeforePurge = bte::data::ReleaseSnapshotReader::open(
      root_ / "Data", selection_.snapshotId);
  ASSERT_TRUE(activeSnapshotBeforePurge.ok())
      << activeSnapshotBeforePurge.error().message;
  const auto activeFirstBeforePurge =
      activeSnapshotBeforePurge.value()->select({
          .symbols = {"SYN"},
          .range = firstRange,
          .timeframe = "ohlcv-1h",
      });
  const auto activeSecondBeforePurge =
      activeSnapshotBeforePurge.value()->select({
          .symbols = {"SYN"},
          .range = secondRange,
          .timeframe = "ohlcv-1h",
      });
  ASSERT_TRUE(activeFirstBeforePurge.ok())
      << activeFirstBeforePurge.error().message;
  ASSERT_TRUE(activeSecondBeforePurge.ok())
      << activeSecondBeforePurge.error().message;

  ASSERT_TRUE(store.value()->moveToTrash(firstResult.value().resultId).ok());
  ASSERT_TRUE(store.value()->purge(firstResult.value().resultId).ok());

  const auto activeSnapshotAfterPurge = bte::data::ReleaseSnapshotReader::open(
      root_ / "Data", selection_.snapshotId);
  ASSERT_TRUE(activeSnapshotAfterPurge.ok())
      << activeSnapshotAfterPurge.error().message;
  const auto activeFirstAfterPurge = activeSnapshotAfterPurge.value()->select({
      .symbols = {"SYN"},
      .range = firstRange,
      .timeframe = "ohlcv-1h",
  });
  const auto activeSecondAfterPurge = activeSnapshotAfterPurge.value()->select({
      .symbols = {"SYN"},
      .range = secondRange,
      .timeframe = "ohlcv-1h",
  });
  ASSERT_TRUE(activeFirstAfterPurge.ok())
      << activeFirstAfterPurge.error().message;
  ASSERT_TRUE(activeSecondAfterPurge.ok())
      << activeSecondAfterPurge.error().message;
  EXPECT_EQ(activeFirstAfterPurge.value().bars,
            activeFirstBeforePurge.value().bars);
  EXPECT_EQ(activeSecondAfterPurge.value().bars,
            activeSecondBeforePurge.value().bars);

  auto observer = bte::results::ResultStore::open(
      root_ / "DisjointSnapshotResults", root_ / "Data");
  ASSERT_TRUE(observer.ok()) << observer.error().message;
  EXPECT_TRUE(observer.value()->recoveryNotices().empty());
  const auto recoveredDrafts = observer.value()->listDrafts();
  ASSERT_TRUE(recoveredDrafts.ok()) << recoveredDrafts.error().message;
  EXPECT_TRUE(recoveredDrafts.value().empty());
  EXPECT_TRUE(std::filesystem::is_regular_file(liveWriterStaging));

  const auto liveResult = liveWriter->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'000'000, .pnlMicrodollars = 0});
  ASSERT_TRUE(liveResult.ok()) << liveResult.error().message;
  liveWriter.reset();
  const auto openedLiveResult =
      store.value()->openResultWithData(liveResult.value().resultId);
  ASSERT_TRUE(openedLiveResult.ok()) << openedLiveResult.error().message;
  EXPECT_EQ(openedLiveResult.value().selection.bars,
            secondSelection.value().bars);
  ASSERT_TRUE(store.value()->moveToTrash(liveResult.value().resultId).ok());
  ASSERT_TRUE(store.value()->purge(liveResult.value().resultId).ok());
  EXPECT_EQ(queryInteger(
                root_ / "Data" / "References.sqlite3",
                "SELECT COUNT(*) FROM segment_references WHERE result_id = '" +
                    secondResult.value().resultId + "' AND segment_id = '" +
                    secondSelection.value().identity.spans.front().segmentId +
                    "'"),
            1);

  ASSERT_TRUE(
      bte::data::removeReleaseSnapshot(root_ / "Data", selection_.snapshotId)
          .ok());
  const auto firstSegmentPath =
      root_ / "Data" / "Segments" /
      (firstSelection.value().identity.spans.front().segmentId + ".btedata");
  const auto secondSegmentPath =
      root_ / "Data" / "Segments" /
      (secondSelection.value().identity.spans.front().segmentId + ".btedata");
  EXPECT_FALSE(std::filesystem::exists(firstSegmentPath));
  EXPECT_TRUE(std::filesystem::is_regular_file(secondSegmentPath));

  const auto afterPurge =
      store.value()->openResultWithData(secondResult.value().resultId);
  ASSERT_TRUE(afterPurge.ok()) << afterPurge.error().message;
  EXPECT_EQ(afterPurge.value().result.canonicalResultHash,
            beforePurge.value().result.canonicalResultHash);
  EXPECT_EQ(afterPurge.value().result.records,
            beforePurge.value().result.records);
  EXPECT_EQ(afterPurge.value().selection.bars,
            beforePurge.value().selection.bars);
  EXPECT_EQ(afterPurge.value().selection.identity.spans,
            beforePurge.value().selection.identity.spans);

  auto missingSegmentPath = secondSegmentPath;
  missingSegmentPath += ".missing";
  std::filesystem::rename(secondSegmentPath, missingSegmentPath);
  const auto missingResult =
      store.value()->openResultWithData(secondResult.value().resultId);
  ASSERT_FALSE(missingResult.ok());
  EXPECT_EQ(missingResult.error().code,
            bte::core::ErrorCode::dataSnapshotUnavailable);
  std::filesystem::rename(missingSegmentPath, secondSegmentPath);

  std::ofstream corruptSegment{secondSegmentPath,
                               std::ios::binary | std::ios::trunc};
  ASSERT_TRUE(corruptSegment.is_open());
  corruptSegment << "corrupt segment";
  corruptSegment.close();
  const auto corruptResult =
      store.value()->openResultWithData(secondResult.value().resultId);
  ASSERT_FALSE(corruptResult.ok());
  EXPECT_EQ(corruptResult.error().code,
            bte::core::ErrorCode::dataSnapshotUnavailable);
}

TEST_F(ResultStoreFixture,
       restoringMissingTrashArtifactDoesNotCreateAnEmptyDatabase) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto trashPath = root_ / "ResultsStore" / "Trash" /
                         (finalized.value().resultId + ".bteresult");

  const auto restored = store.value()->restore(finalized.value().resultId);
  EXPECT_FALSE(restored.ok());
  EXPECT_FALSE(std::filesystem::exists(trashPath));
  EXPECT_TRUE(store.value()->openResult(finalized.value().resultId).ok());
}

TEST_F(ResultStoreFixture,
       corruptPromotedResultIsListedUnavailableAndCannotOpen) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  std::ofstream corrupt{root_ / "ResultsStore" / "Results" /
                            (finalized.value().resultId + ".bteresult"),
                        std::ios::binary | std::ios::trunc};
  corrupt << "corrupt";
  corrupt.close();

  auto listed = store.value()->list();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 1);
  EXPECT_FALSE(listed.value().front().available);
  const auto opened = store.value()->openResult(finalized.value().resultId);
  ASSERT_FALSE(opened.ok());
  EXPECT_EQ(opened.error().code, bte::core::ErrorCode::schemaMismatch);
}

TEST_F(ResultStoreFixture,
       restartRecoversCompleteAndZeroBarPrefixesAsInterruptedDrafts) {
  std::string recoverableId;
  std::string emptyId;
  {
    auto store =
        bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto recoverable = store.value()->begin(descriptor());
    ASSERT_TRUE(recoverable.ok()) << recoverable.error().message;
    recoverableId = recoverable.value()->resultId();
    ASSERT_TRUE(recoverable.value()->append(records()).ok());
    auto empty = store.value()->begin(descriptor());
    ASSERT_TRUE(empty.ok()) << empty.error().message;
    emptyId = empty.value()->resultId();
  }

  auto recovered =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  const auto active = recovered.value()->list();
  ASSERT_TRUE(active.ok());
  EXPECT_TRUE(active.value().empty());
  EXPECT_TRUE(std::filesystem::exists(root_ / "ResultsStore" / "Drafts" /
                                      (recoverableId + ".bteresult")));
  ASSERT_TRUE(recovered.value()->publishDraft(recoverableId).ok());
  auto opened = recovered.value()->openResult(recoverableId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().status, bte::results::RunStatus::interrupted);
  EXPECT_EQ(opened.value().records, records());
  EXPECT_FALSE(opened.value().summary.finalEquityMicrodollars.has_value());
  EXPECT_TRUE(std::filesystem::exists(root_ / "ResultsStore" / "Drafts" /
                                      (emptyId + ".bteresult")));
  ASSERT_TRUE(recovered.value()->publishDraft(emptyId).ok());
  auto empty = recovered.value()->openResult(emptyId);
  ASSERT_TRUE(empty.ok());
  EXPECT_EQ(empty.value().status, bte::results::RunStatus::interrupted);
  EXPECT_TRUE(empty.value().records.empty());
  EXPECT_FALSE(empty.value().summary.finalEquityMicrodollars.has_value());
}

TEST_F(ResultStoreFixture,
       importCreatesValidatedCopyWithIndependentIdentityAndRetention) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto original = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(original.ok()) << original.error().message;
  const auto source = root_ / "ResultsStore" / "Results" /
                      (original.value().resultId + ".bteresult");

  auto imported = store.value()->importResult(source);

  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_NE(imported.value().resultId, original.value().resultId);
  EXPECT_EQ(imported.value().canonicalResultHash,
            original.value().canonicalResultHash);
  EXPECT_TRUE(std::filesystem::exists(source));
  auto opened = store.value()->openResult(imported.value().resultId);
  ASSERT_TRUE(opened.ok()) << opened.error().message;
  EXPECT_EQ(opened.value().records, records());

  ASSERT_TRUE(store.value()->moveToTrash(imported.value().resultId).ok());
  ASSERT_TRUE(store.value()->purge(imported.value().resultId).ok());
  for (const auto &span : selection_.spans) {
    EXPECT_TRUE(std::filesystem::exists(root_ / "Data" / "Segments" /
                                        (span.segmentId + ".btedata")));
  }
}

TEST_F(ResultStoreFixture, promotionCollisionNeverOverwritesExistingArtifact) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto collision = root_ / "ResultsStore" / "Results" /
                         (writer.value()->resultId() + ".bteresult");
  {
    std::ofstream sentinel{collision};
    sentinel << "do-not-overwrite";
  }

  const auto promoted = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});

  ASSERT_FALSE(promoted.ok());
  std::ifstream sentinel{collision};
  std::string content;
  std::getline(sentinel, content);
  EXPECT_EQ(content, "do-not-overwrite");
}

TEST_F(ResultStoreFixture, importRejectsCorruptAndUnknownSchemaSources) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto corrupt = root_ / "corrupt.bteresult";
  {
    std::ofstream output{corrupt};
    output << "not sqlite";
  }

  const auto imported = store.value()->importResult(corrupt);

  ASSERT_FALSE(imported.ok());
  EXPECT_EQ(imported.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_TRUE(std::filesystem::is_empty(root_ / "ResultsStore" / "Results"));
}

TEST_F(ResultStoreFixture, trashAndRestoreCollisionsNeverClobberArtifacts) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto filename = finalized.value().resultId + ".bteresult";
  const auto active = root_ / "ResultsStore" / "Results" / filename;
  const auto trash = root_ / "ResultsStore" / "Trash" / filename;
  {
    std::ofstream sentinel{trash};
    sentinel << "trash-sentinel";
  }

  const auto trashed = store.value()->moveToTrash(finalized.value().resultId);

  ASSERT_FALSE(trashed.ok());
  EXPECT_TRUE(std::filesystem::exists(active));
  std::ifstream trashInput{trash};
  std::string content;
  std::getline(trashInput, content);
  EXPECT_EQ(content, "trash-sentinel");
  trashInput.close();

  std::filesystem::remove(trash);
  ASSERT_TRUE(store.value()->moveToTrash(finalized.value().resultId).ok());
  {
    std::ofstream sentinel{active};
    sentinel << "active-sentinel";
  }

  const auto restored = store.value()->restore(finalized.value().resultId);

  ASSERT_FALSE(restored.ok());
  EXPECT_TRUE(std::filesystem::exists(trash));
  std::ifstream activeInput{active};
  std::getline(activeInput, content);
  EXPECT_EQ(content, "active-sentinel");
}

TEST_F(ResultStoreFixture, injectedRecordAndHashFailuresRemainRetryable) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::recordTransaction);
  const auto failedAppend = writer.value()->append(records());
  ASSERT_FALSE(failedAppend.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::hashFinalization);
  const auto failedFinalize = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_FALSE(failedFinalize.ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  EXPECT_TRUE(finalized.ok()) << finalized.error().message;
}

TEST_F(ResultStoreFixture,
       injectedLowLevelWriteFailuresRollbackAndRemainRetryable) {
  using bte::results::testing::FailurePoint;
  const std::vector<FailurePoint> appendFailures{
      FailurePoint::sqlExecution,           FailurePoint::statementPreparation,
      FailurePoint::integerBinding,         FailurePoint::textBinding,
      FailurePoint::optionalIntegerBinding, FailurePoint::statementExecution,
  };
  for (std::size_t index = 0; index < appendFailures.size(); ++index) {
    auto store = bte::results::ResultStore::open(
        root_ / ("AppendFault" + std::to_string(index)), root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    bte::results::testing::failNext(appendFailures[index]);
    const auto failed = writer.value()->append(records());
    ASSERT_FALSE(failed.ok()) << index;
    EXPECT_EQ(failed.error().code, bte::core::ErrorCode::internal) << index;
    EXPECT_TRUE(writer.value()->append(records()).ok()) << index;
  }

  const std::vector<FailurePoint> finalizationFailures{
      FailurePoint::sqlExecution,           FailurePoint::statementPreparation,
      FailurePoint::optionalIntegerBinding, FailurePoint::statementExecution,
      FailurePoint::integerBinding,         FailurePoint::textBinding,
  };
  for (std::size_t index = 0; index < finalizationFailures.size(); ++index) {
    auto store = bte::results::ResultStore::open(
        root_ / ("FinalizeFault" + std::to_string(index)), root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    ASSERT_TRUE(writer.value()->append(records()).ok());
    bte::results::testing::failNext(finalizationFailures[index]);
    const auto failed = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    ASSERT_FALSE(failed.ok()) << index;
    EXPECT_EQ(failed.error().code, bte::core::ErrorCode::internal) << index;
    const auto retried = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    EXPECT_TRUE(retried.ok()) << index << ": " << retried.error().message;
  }
}

TEST_F(ResultStoreFixture, injectedDatabaseAndSchemaFailuresFailClosed) {
  using bte::results::testing::FailurePoint;
  bte::results::testing::failNext(FailurePoint::databaseOpen);
  EXPECT_FALSE(
      bte::results::ResultStore::open(root_ / "OpenFault", root_ / "Data")
          .ok());

  const std::vector<FailurePoint> schemaFailures{
      FailurePoint::sqlExecution,       FailurePoint::statementPreparation,
      FailurePoint::integerBinding,     FailurePoint::textBinding,
      FailurePoint::statementExecution,
  };
  for (std::size_t index = 0; index < schemaFailures.size(); ++index) {
    auto store = bte::results::ResultStore::open(
        root_ / ("SchemaFault" + std::to_string(index)), root_ / "Data");
    ASSERT_TRUE(store.ok());
    bte::results::testing::failNext(schemaFailures[index]);
    const auto writer = store.value()->begin(descriptor());
    EXPECT_FALSE(writer.ok()) << index;
    EXPECT_EQ(writer.error().code, bte::core::ErrorCode::internal) << index;
  }
}

TEST_F(ResultStoreFixture,
       filesystemAndCatalogFaultsPreserveSourceAndDestinationArtifacts) {
  const auto blockedRoot = root_ / "BlockedRoot";
  std::ofstream blocked{blockedRoot};
  blocked << "not-a-directory";
  blocked.close();
  EXPECT_FALSE(
      bte::results::ResultStore::open(blockedRoot, root_ / "Data").ok());

  const auto catalogBlockedRoot = root_ / "CatalogBlocked";
  std::filesystem::create_directories(catalogBlockedRoot / "Catalog.sqlite3");
  EXPECT_FALSE(
      bte::results::ResultStore::open(catalogBlockedRoot, root_ / "Data").ok());

  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  std::filesystem::remove_all(root_ / "ResultsStore" / "Results");
  std::ofstream resultsFile{root_ / "ResultsStore" / "Results"};
  resultsFile << "not-a-directory";
  resultsFile.close();
  EXPECT_FALSE(store.value()->list().ok());

  const auto purgeId = std::string(32, 'a');
  std::filesystem::create_directories(root_ / "ResultsStore" / "Trash" /
                                      (purgeId + ".bteresult") / "child");
  const auto purged = store.value()->purge(purgeId);
  ASSERT_FALSE(purged.ok());
  EXPECT_EQ(purged.error().code, bte::core::ErrorCode::internal);
}

TEST_F(ResultStoreFixture,
       missingCatalogDirectoryReturnsTypedErrorAndRetryKeepsResultsUsable) {
  const auto storeRoot = root_ / "CatalogDirectoryRetry";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto published = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(published.ok()) << published.error().message;

  const auto resultsDirectory = storeRoot / "Results";
  const auto hiddenDirectory = storeRoot / "ResultsBeforeRetry";
  std::filesystem::rename(resultsDirectory, hiddenDirectory);
  const auto unavailable = store.value()->list();
  ASSERT_FALSE(unavailable.ok());
  EXPECT_EQ(unavailable.error().code, bte::core::ErrorCode::internal);

  std::filesystem::rename(hiddenDirectory, resultsDirectory);
  const auto retried = store.value()->list();
  ASSERT_TRUE(retried.ok()) << retried.error().message;
  ASSERT_EQ(retried.value().size(), 1U);
  EXPECT_TRUE(retried.value().front().available);
  EXPECT_EQ(retried.value().front().resultId, published.value().resultId);
  EXPECT_EQ(retried.value().front().canonicalResultHash,
            published.value().canonicalResultHash);
  const auto reopened = store.value()->openResult(published.value().resultId);
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  EXPECT_EQ(reopened.value().records, records());
}

TEST_F(ResultStoreFixture,
       injectedClosePromotionAndCatalogFailuresRecoverTerminalResult) {
  using bte::results::testing::FailurePoint;
  for (const auto point : {FailurePoint::close, FailurePoint::promotion,
                           FailurePoint::catalogVisibility}) {
    const auto suffix = std::to_string(static_cast<int>(point));
    const auto storeRoot = root_ / ("Store" + suffix);
    std::string resultId;
    {
      auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
      ASSERT_TRUE(store.ok()) << store.error().message;
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok()) << writer.error().message;
      resultId = writer.value()->resultId();
      EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
      ASSERT_TRUE(writer.value()->append(records()).ok());
      bte::results::testing::failNext(point);
      const auto failed = writer.value()->finalizeAndPromote(
          bte::results::RunStatus::completed,
          {.finalEquityMicrodollars = 100'009'900'000,
           .pnlMicrodollars = 9'900});
      ASSERT_FALSE(failed.ok());
      const auto visibleBeforeRecovery = store.value()->list();
      ASSERT_TRUE(visibleBeforeRecovery.ok());
      EXPECT_TRUE(visibleBeforeRecovery.value().empty())
          << "failed finalization must not publish at point "
          << static_cast<int>(point);
    }
    bte::results::testing::clearFailure();

    auto recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(recovered.ok()) << recovered.error().message;
    ASSERT_TRUE(recovered.value()->publishDraft(resultId).ok());
    auto opened = recovered.value()->openResult(resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().status, bte::results::RunStatus::completed);
    EXPECT_EQ(opened.value().records, records());
  }
}

TEST_F(ResultStoreFixture,
       injectedSchemaCreationIsPreservedWithRecoveryNotice) {
  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::schemaCreation);
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto failed = store.value()->begin(descriptor());
  ASSERT_FALSE(failed.ok());
  bte::results::testing::clearFailure();
  store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  EXPECT_FALSE(std::filesystem::is_empty(root_ / "ResultsStore" / "Staging"));
  EXPECT_TRUE(std::filesystem::is_empty(root_ / "ResultsStore" / "Quarantine"));
  ASSERT_EQ(store.value()->recoveryNotices().size(), 1U);
  EXPECT_EQ(store.value()->recoveryNotices().front().reason,
            bte::results::ResultRecoveryReason::invalidPrefix);
}

TEST_F(ResultStoreFixture,
       thousandEntryCatalogKeepsValidResultAvailableAndSortsDeterministically) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  for (std::size_t index = 0; index < 999; ++index) {
    const auto suffix = std::to_string(index);
    const auto resultId = std::string(32 - suffix.size(), '0') + suffix;
    std::ofstream unavailable{root_ / "ResultsStore" / "Results" /
                              (resultId + ".bteresult")};
    unavailable << "unavailable";
  }

  const auto listedAt = std::chrono::steady_clock::now();
  auto listed = store.value()->list();
  const auto listMilliseconds =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - listedAt)
          .count();

  ASSERT_TRUE(listed.ok()) << listed.error().message;
  RecordProperty("listMilliseconds", listMilliseconds);
  ASSERT_EQ(listed.value().size(), 1'000);
  EXPECT_EQ(std::ranges::count_if(
                listed.value(),
                [](const auto &summary) { return summary.available; }),
            1);
  EXPECT_TRUE(std::ranges::is_sorted(
      listed.value(), [](const auto &left, const auto &right) {
        if (left.savedUtcMillis != right.savedUtcMillis) {
          return left.savedUtcMillis > right.savedUtcMillis;
        }
        return left.resultId < right.resultId;
      }));
}

TEST_F(ResultStoreFixture,
       validatedSummaryCarriesRunMetadataAcrossCatalogIndexHits) {
  auto store = bte::results::ResultStore::open(root_ / "VerifiedMetadata",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto run = descriptor();
  run.strategyId = "strategy-alpha";
  run.universe = {"SYN", "ALT"};
  run.provenance.timeframe = run.dataSelection.timeframe;
  auto writer = store.value()->begin(run);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto uncached = store.value()->list();
  ASSERT_TRUE(uncached.ok()) << uncached.error().message;
  ASSERT_EQ(uncached.value().size(), 1U);
  const auto expectRunMetadata = [](const auto &summary) {
    EXPECT_EQ(summary.strategyId, "strategy-alpha");
    EXPECT_EQ(summary.universe, (std::vector<std::string>{"SYN", "ALT"}));
    EXPECT_EQ(summary.timeframe, "ohlcv-1h");
    EXPECT_EQ(summary.runRangeStartUtcMillis,
              bte::core::time::toUnixMillis(
                  bte::core::time::parseIso8601("2024-01-01 23:00:00+00:00")
                      .value()));
    EXPECT_EQ(summary.runRangeEndUtcMillis,
              bte::core::time::toUnixMillis(
                  bte::core::time::parseIso8601("2024-01-02 01:00:00+00:00")
                      .value()));
  };
  expectRunMetadata(uncached.value().front());
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 1U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);
  {
    auto index = bte::results::detail::ResultCatalogSummaryIndex::open(
        root_ / "VerifiedMetadata" / "Catalog.sqlite3");
    ASSERT_TRUE(index.ok()) << index.error().message;
    const auto entries = index.value()->readEntries();
    ASSERT_EQ(entries.size(), 1U);
    const auto &entry = entries.begin()->second;
    EXPECT_EQ(entry.metadataHash, bte::core::sha256(entry.metadataJson));
    const auto metadata = bte::core::parseCanonicalJson(entry.metadataJson);
    ASSERT_TRUE(metadata.ok()) << metadata.error().message;
    EXPECT_EQ(metadata.value().at("strategyId"), "strategy-alpha");
    EXPECT_EQ(metadata.value().at("timeframe"), "ohlcv-1h");
  }

  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto cached = store.value()->list();
  ASSERT_TRUE(cached.ok()) << cached.error().message;
  ASSERT_EQ(cached.value().size(), 1U);
  expectRunMetadata(cached.value().front());
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 1U);
}

TEST_F(ResultStoreFixture,
       malformedCachedSelectionValuesFallBackToValidatedArtifact) {
  const auto storeRoot = root_ / "MalformedCachedSelection";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto validated = store.value()->list();
  ASSERT_TRUE(validated.ok()) << validated.error().message;
  ASSERT_EQ(validated.value().size(), 1U);

  auto index = bte::results::detail::ResultCatalogSummaryIndex::open(
      storeRoot / "Catalog.sqlite3");
  ASSERT_TRUE(index.ok()) << index.error().message;
  const auto entries = index.value()->readEntries();
  ASSERT_EQ(entries.size(), 1U);
  const auto resultId = finalized.value().resultId;
  auto validEntry = entries.at(resultId);

  const std::array malformedFirstRows{nlohmann::json{1}, nlohmann::json{""},
                                      nlohmann::json{"not-an-integer"}};
  for (const auto &malformedFirstRow : malformedFirstRows) {
    auto selection = bte::core::parseCanonicalJson(validEntry.selectionJson);
    ASSERT_TRUE(selection.ok()) << selection.error().message;
    auto selectionJson = std::move(selection).value();
    selectionJson["spans"].front()["firstRow"] = malformedFirstRow;
    auto serializedSelection = bte::core::serializeCanonicalJson(selectionJson);
    ASSERT_TRUE(serializedSelection.ok())
        << serializedSelection.error().message;

    auto malformedEntry = validEntry;
    malformedEntry.selectionJson = serializedSelection.value();
    malformedEntry.selectionHash =
        bte::core::sha256(malformedEntry.selectionJson);
    malformedEntry.entryHash =
        testValidatedSummaryIndexDigest(resultId, malformedEntry);
    ASSERT_TRUE(index.value()->replaceEntry(resultId, malformedEntry).ok());

    bte::results::testing::resetCatalogSummaryIndexCounts();
    const auto fallback = store.value()->list();
    ASSERT_TRUE(fallback.ok()) << fallback.error().message;
    ASSERT_EQ(fallback.value().size(), 1U);
    EXPECT_TRUE(fallback.value().front().available);
    EXPECT_EQ(fallback.value().front().resultId, resultId);
    EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(),
              1U);
    EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(),
              0U);

    const auto rebuiltEntries = index.value()->readEntries();
    ASSERT_EQ(rebuiltEntries.size(), 1U);
    validEntry = rebuiltEntries.at(resultId);
  }
}

TEST_F(ResultStoreFixture,
       legacySummaryIndexFallsBackToValidationAndRebuildsMetadata) {
  const auto storeRoot = root_ / "LegacyMetadataIndex";
  auto resultId = std::string{};
  {
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto run = descriptor();
    run.strategyId = "strategy-legacy-index";
    auto writer = store.value()->begin(run);
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->append(records()).ok());
    ASSERT_TRUE(
        writer.value()
            ->finalizeAndPromote(bte::results::RunStatus::completed,
                                 {.finalEquityMicrodollars = 100'009'900'000,
                                  .pnlMicrodollars = 9'900})
            .ok());
    const auto original = store.value()->list();
    ASSERT_TRUE(original.ok()) << original.error().message;
    ASSERT_EQ(original.value().size(), 1U);
    resultId = original.value().front().resultId;
    EXPECT_EQ(original.value().front().strategyId, "strategy-legacy-index");
  }
  executeSql(storeRoot / "Catalog.sqlite3",
             "ALTER TABLE validated_artifacts DROP COLUMN metadata_json; "
             "ALTER TABLE validated_artifacts DROP COLUMN metadata_sha256");
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;

  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto rebuilt = store.value()->list();
  ASSERT_TRUE(rebuilt.ok()) << rebuilt.error().message;
  ASSERT_EQ(rebuilt.value().size(), 1U);
  EXPECT_EQ(rebuilt.value().front().resultId, resultId);
  EXPECT_TRUE(rebuilt.value().front().available);
  EXPECT_EQ(rebuilt.value().front().strategyId, "strategy-legacy-index");
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 1U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);

  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto cached = store.value()->list();
  ASSERT_TRUE(cached.ok()) << cached.error().message;
  ASSERT_EQ(cached.value().size(), 1U);
  EXPECT_EQ(cached.value().front().strategyId, "strategy-legacy-index");
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 0U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 1U);
}

TEST_F(ResultStoreFixture, concurrentCatalogInitializationsAreSerialized) {
  const auto storeRoot = root_ / "ConcurrentLegacyMetadataIndex";
  {
    auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
  }
  executeSql(storeRoot / "Catalog.sqlite3",
             "ALTER TABLE validated_artifacts DROP COLUMN metadata_json; "
             "ALTER TABLE validated_artifacts DROP COLUMN metadata_sha256");

  std::mutex hookMutex;
  std::condition_variable hookChanged;
  std::uint32_t initializationCount = 0;
  std::uint32_t migrationArrivals = 0;
  std::uint32_t activeInitializations = 0;
  std::uint32_t maximumActiveInitializations = 0;
  std::uint32_t lockAttemptCount = 0;
  std::uint32_t columnChecks = 0;
  bte::results::testing::setCatalogInitializationLockAttemptHook([&] {
    std::unique_lock lock{hookMutex};
    ++lockAttemptCount;
    hookChanged.notify_all();
    if (lockAttemptCount == 1) {
      static_cast<void>(
          hookChanged.wait_for(lock, std::chrono::seconds{1},
                               [&] { return lockAttemptCount >= 2; }));
    }
  });
  bte::results::testing::setCatalogInitializationHook([&] {
    std::unique_lock lock{hookMutex};
    ++initializationCount;
    ++activeInitializations;
    if (activeInitializations > maximumActiveInitializations) {
      maximumActiveInitializations = activeInitializations;
    }
    hookChanged.notify_all();
  });
  bte::results::testing::setCatalogInitializationFinishedHook([&] {
    const std::scoped_lock lock{hookMutex};
    --activeInitializations;
    hookChanged.notify_all();
  });
  bte::results::testing::setCatalogMigrationBeforeBeginHook([&] {
    std::unique_lock lock{hookMutex};
    ++migrationArrivals;
    hookChanged.notify_all();
    static_cast<void>(
        hookChanged.wait_for(lock, std::chrono::milliseconds{250},
                             [&] { return migrationArrivals >= 2; }));
  });
  bte::results::testing::setCatalogMigrationCheckHook([&] {
    const std::scoped_lock lock{hookMutex};
    ++columnChecks;
  });

  struct CatalogInitializationTestHookReset final {
    ~CatalogInitializationTestHookReset() {
      bte::results::testing::setCatalogInitializationLockAttemptHook({});
      bte::results::testing::setCatalogInitializationHook({});
      bte::results::testing::setCatalogInitializationFinishedHook({});
      bte::results::testing::setCatalogMigrationBeforeBeginHook({});
      bte::results::testing::setCatalogMigrationCheckHook({});
    }
  } hookReset;

  const auto openStore = [&] {
    return bte::results::ResultStore::open(storeRoot, root_ / "Data");
  };
  auto first = std::async(std::launch::async, openStore);
  auto second = std::async(std::launch::async, openStore);
  auto firstStore = first.get();
  auto secondStore = second.get();

  EXPECT_EQ(initializationCount, 2U);
  EXPECT_EQ(maximumActiveInitializations, 1U);
  EXPECT_EQ(lockAttemptCount, 2U);
  EXPECT_EQ(columnChecks, 2U);
  ASSERT_TRUE(firstStore.ok()) << firstStore.error().message;
  ASSERT_TRUE(secondStore.ok())
      << secondStore.error().message
      << "; catalog initialization count=" << initializationCount;
  EXPECT_EQ(queryInteger(storeRoot / "Catalog.sqlite3",
                         "SELECT COUNT(*) FROM pragma_table_info("
                         "'validated_artifacts') WHERE name IN "
                         "('metadata_json','metadata_sha256')"),
            2);
}

TEST_F(ResultStoreFixture, catalogInitializationRejectsCatalogSymlinkLoop) {
  const auto storeRoot = root_ / "CatalogSymlinkLoop";
  std::filesystem::create_directories(storeRoot);
  std::filesystem::create_symlink("Catalog.sqlite3",
                                  storeRoot / "Catalog.sqlite3");

  const auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_FALSE(store.ok());
  EXPECT_EQ(store.error().code, bte::core::ErrorCode::permissionDenied);
  EXPECT_NE(store.error().message.find("Unable to resolve Result catalog path"),
            std::string::npos);
}

TEST_F(ResultStoreFixture,
       tamperedSummaryMetadataAndChangedArtifactRequireFullValidation) {
  const auto storeRoot = root_ / "TamperedMetadataIndex";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto run = descriptor();
  run.strategyId = "strategy-tamper-test";
  auto writer = store.value()->begin(run);
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  ASSERT_TRUE(
      writer.value()
          ->finalizeAndPromote(bte::results::RunStatus::completed,
                               {.finalEquityMicrodollars = 100'009'900'000,
                                .pnlMicrodollars = 9'900})
          .ok());
  const auto original = store.value()->list();
  ASSERT_TRUE(original.ok()) << original.error().message;
  ASSERT_EQ(original.value().size(), 1U);
  const auto resultId = original.value().front().resultId;
  executeSql(storeRoot / "Catalog.sqlite3",
             "UPDATE validated_artifacts SET metadata_json='{}' WHERE "
             "result_id='" +
                 resultId + "'");

  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto recovered = store.value()->list();
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  ASSERT_EQ(recovered.value().size(), 1U);
  EXPECT_TRUE(recovered.value().front().available);
  EXPECT_EQ(recovered.value().front().strategyId, "strategy-tamper-test");
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 1U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);

  const auto artifactPath = storeRoot / "Results" / (resultId + ".bteresult");
  executeSql(artifactPath,
             "UPDATE result_meta SET saved_utc_ms=saved_utc_ms+1");
  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto changedArtifact = store.value()->list();
  ASSERT_TRUE(changedArtifact.ok()) << changedArtifact.error().message;
  ASSERT_EQ(changedArtifact.value().size(), 1U);
  EXPECT_TRUE(changedArtifact.value().front().available);
  EXPECT_EQ(changedArtifact.value().front().strategyId, "strategy-tamper-test");
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 1U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);
}

TEST_F(ResultStoreFixture, hundredEntryCatalogReportsP95ToUsableRows) {
  constexpr std::size_t artifactCount = 100;
  constexpr std::size_t warmupCount = 2;
  constexpr std::size_t measuredCount = 20;
  auto store =
      bte::results::ResultStore::open(root_ / "CatalogP95", root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const bte::results::FinalSummary summary{
      .finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900};
  for (std::size_t index = 0; index < artifactCount; ++index) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok()) << index << ": " << writer.error().message;
    ASSERT_TRUE(writer.value()->append(records()).ok()) << index;
    const auto finalized = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed, summary);
    ASSERT_TRUE(finalized.ok()) << index << ": " << finalized.error().message;
  }

  const auto dataValidationStarted = std::chrono::steady_clock::now();
  for (std::size_t index = 0; index < artifactCount; ++index) {
    const auto reader =
        bte::data::ReleaseSnapshotReader::openExact(root_ / "Data", selection_);
    ASSERT_TRUE(reader.ok()) << reader.error().message;
  }
  const auto dataValidationMicroseconds =
      std::chrono::duration_cast<std::chrono::microseconds>(
          std::chrono::steady_clock::now() - dataValidationStarted)
          .count();
  RecordProperty("dataValidation100SelectionsMicroseconds",
                 dataValidationMicroseconds);

  bte::data::testing::resetSnapshotSegmentReadCount();
  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto firstCatalog = store.value()->list();
  ASSERT_TRUE(firstCatalog.ok()) << firstCatalog.error().message;
  ASSERT_EQ(firstCatalog.value().size(), artifactCount);
  EXPECT_EQ(bte::data::testing::snapshotSegmentReadCount(),
            selection_.spans.size());
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(),
            artifactCount);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);

  for (std::size_t index = 0; index < warmupCount; ++index) {
    const auto listed = store.value()->list();
    ASSERT_TRUE(listed.ok()) << listed.error().message;
    ASSERT_EQ(listed.value().size(), artifactCount);
  }
  bte::results::testing::resetCatalogSummaryIndexTimings();
  std::vector<std::int64_t> latenciesMicroseconds;
  latenciesMicroseconds.reserve(measuredCount);
  for (std::size_t index = 0; index < measuredCount; ++index) {
    const auto started = std::chrono::steady_clock::now();
    const auto listed = store.value()->list();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    ASSERT_TRUE(listed.ok()) << listed.error().message;
    ASSERT_EQ(listed.value().size(), artifactCount);
    EXPECT_EQ(
        std::ranges::count_if(
            listed.value(), [](const auto &entry) { return entry.available; }),
        artifactCount);
    latenciesMicroseconds.push_back(elapsed);
  }
  const auto nearestRank95 = [](const std::vector<std::int64_t> &samples) {
    auto ordered = samples;
    std::ranges::sort(ordered);
    const auto rank = (ordered.size() * 95U + 99U) / 100U;
    return ordered.at(rank - 1U);
  };
  RecordProperty("catalogArtifactCount", artifactCount);
  RecordProperty("catalogMeasuredSamples", measuredCount);
  RecordProperty("catalogP95Microseconds",
                 nearestRank95(latenciesMicroseconds));
  RecordProperty("catalogP95SamplesMicroseconds",
                 nlohmann::json{latenciesMicroseconds}.dump());
  RecordProperty(
      "catalogMeasuredHashMicroseconds",
      bte::results::testing::catalogArtifactHashMicrosecondsForTesting());
  RecordProperty(
      "catalogMeasuredSelectionCheckMicroseconds",
      bte::results::testing::catalogSelectionCheckMicrosecondsForTesting());
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(),
            artifactCount);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(),
            artifactCount * (warmupCount + measuredCount));

  const auto catalogIndex = root_ / "CatalogP95" / "Catalog.sqlite3";
  const auto hiddenCatalogIndex =
      root_ / "CatalogP95" / "Catalog.sqlite3.full-validation-baseline";
  std::error_code renameError;
  std::filesystem::rename(catalogIndex, hiddenCatalogIndex, renameError);
  ASSERT_FALSE(renameError) << renameError.message();
  bte::results::testing::resetCatalogSummaryIndexCounts();
  for (std::size_t index = 0; index < warmupCount; ++index) {
    const auto listed = store.value()->list();
    ASSERT_TRUE(listed.ok()) << listed.error().message;
    ASSERT_EQ(listed.value().size(), artifactCount);
    EXPECT_EQ(
        std::ranges::count_if(
            listed.value(), [](const auto &entry) { return entry.available; }),
        artifactCount);
  }
  std::vector<std::int64_t> fullValidationLatenciesMicroseconds;
  fullValidationLatenciesMicroseconds.reserve(measuredCount);
  for (std::size_t index = 0; index < measuredCount; ++index) {
    const auto started = std::chrono::steady_clock::now();
    const auto listed = store.value()->list();
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                             std::chrono::steady_clock::now() - started)
                             .count();
    ASSERT_TRUE(listed.ok()) << listed.error().message;
    ASSERT_EQ(listed.value().size(), artifactCount);
    EXPECT_EQ(
        std::ranges::count_if(
            listed.value(), [](const auto &entry) { return entry.available; }),
        artifactCount);
    fullValidationLatenciesMicroseconds.push_back(elapsed);
  }
  const auto baselineP95Microseconds =
      nearestRank95(fullValidationLatenciesMicroseconds);
  RecordProperty("catalogFullValidationBaselineP95Microseconds",
                 baselineP95Microseconds);
  RecordProperty("catalogFullValidationSamplesMicroseconds",
                 nlohmann::json{fullValidationLatenciesMicroseconds}.dump());
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(),
            artifactCount * (warmupCount + measuredCount));
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(), 0U);
  renameError.clear();
  std::filesystem::rename(hiddenCatalogIndex, catalogIndex, renameError);
  ASSERT_FALSE(renameError) << renameError.message();

  const auto renamedId = firstCatalog.value().front().resultId;
  ASSERT_TRUE(store.value()->renameResult(renamedId, "Catalog Refresh").ok());
  bte::results::testing::resetCatalogSummaryIndexCounts();
  const auto refreshedCatalog = store.value()->list();
  ASSERT_TRUE(refreshedCatalog.ok()) << refreshedCatalog.error().message;
  const auto refreshed = std::ranges::find_if(
      refreshedCatalog.value(),
      [&renamedId](const auto &entry) { return entry.resultId == renamedId; });
  ASSERT_NE(refreshed, refreshedCatalog.value().end());
  EXPECT_TRUE(refreshed->available);
  EXPECT_EQ(refreshed->displayName, "Catalog Refresh");
  EXPECT_EQ(bte::results::testing::catalogFullValidationCountForTesting(), 1U);
  EXPECT_EQ(bte::results::testing::catalogSummaryIndexHitCountForTesting(),
            artifactCount - 1U);
}

TEST_F(ResultStoreFixture,
       delayedFaultInjectionExercisesEverySchemaPersistenceStage) {
  using bte::results::testing::FailurePoint;
  const std::vector<std::pair<FailurePoint, std::uint32_t>> faultCounts{
      {FailurePoint::statementPreparation, 5},
      {FailurePoint::textBinding, 14},
      {FailurePoint::integerBinding, 16},
      {FailurePoint::statementExecution, 5},
  };
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      const auto suffix = std::to_string(static_cast<int>(point)) + "-" +
                          std::to_string(occurrence);
      auto store = bte::results::ResultStore::open(
          root_ / ("SchemaStage-" + suffix), root_ / "Data");
      ASSERT_TRUE(store.ok()) << suffix;
      bte::results::testing::failAfter(point, occurrence);
      const auto writer = store.value()->begin(descriptor());
      EXPECT_FALSE(writer.ok()) << suffix;
      bte::results::testing::clearFailure();
    }
  }
}

TEST_F(ResultStoreFixture,
       catalogSummaryIndexFailuresFallBackToValidatedArtifacts) {
  auto store = bte::results::ResultStore::open(root_ / "CatalogIndexFailures",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::databaseOpen);
  const auto openFailure = store.value()->list();
  bte::results::testing::clearFailure();
  ASSERT_TRUE(openFailure.ok()) << openFailure.error().message;
  ASSERT_EQ(openFailure.value().size(), 1U);
  EXPECT_TRUE(openFailure.value().front().available);

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::statementPreparation);
  const auto writeFailure = store.value()->list();
  bte::results::testing::clearFailure();
  ASSERT_TRUE(writeFailure.ok()) << writeFailure.error().message;
  ASSERT_EQ(writeFailure.value().size(), 1U);
  EXPECT_TRUE(writeFailure.value().front().available);
}

TEST_F(ResultStoreFixture,
       catalogSummaryIndexReportsEveryPersistenceBoundaryFailure) {
  using bte::results::detail::CatalogSummaryIndexEntry;
  using bte::results::detail::ResultCatalogSummaryIndex;
  using bte::results::testing::FailurePoint;
  const auto catalogRoot = root_ / "CatalogIndexBoundaries";
  auto store = bte::results::ResultStore::open(catalogRoot, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto catalogPath = catalogRoot / "Catalog.sqlite3";
  auto index = ResultCatalogSummaryIndex::open(catalogPath);
  ASSERT_TRUE(index.ok()) << index.error().message;
  const CatalogSummaryIndexEntry entry{
      .artifactHash = std::string(64, 'a'),
      .displayName = "Boundary test",
      .canonicalHash = std::string(64, 'b'),
      .status = 1,
      .savedUtcMillis = 1,
      .selectionJson = "{}",
      .selectionHash = std::string(64, 'c'),
      .metadataJson = "{}",
      .metadataHash = {},
      .entryHash = std::string(64, 'd'),
  };

  for (const auto point :
       {FailurePoint::statementPreparation, FailurePoint::textBinding,
        FailurePoint::integerBinding, FailurePoint::statementExecution}) {
    bte::results::testing::failNext(point);
    const auto failed = index.value()->replaceEntry("result-boundary", entry);
    bte::results::testing::clearFailure();
    EXPECT_FALSE(failed.ok()) << static_cast<int>(point);
  }

  executeSql(catalogPath, "DROP TABLE validated_artifacts");
  EXPECT_TRUE(index.value()->readEntries().empty());
  const auto missingTable =
      index.value()->replaceEntry("result-boundary", entry);
  ASSERT_FALSE(missingTable.ok());

  const auto triggerRoot = root_ / "CatalogIndexExecutionFailure";
  auto triggerStore =
      bte::results::ResultStore::open(triggerRoot, root_ / "Data");
  ASSERT_TRUE(triggerStore.ok()) << triggerStore.error().message;
  const auto triggerPath = triggerRoot / "Catalog.sqlite3";
  executeSql(triggerPath,
             "CREATE TRIGGER reject_catalog_insert BEFORE INSERT ON "
             "validated_artifacts BEGIN SELECT RAISE(ABORT, 'injected'); END");
  auto triggerIndex = ResultCatalogSummaryIndex::open(triggerPath);
  ASSERT_TRUE(triggerIndex.ok()) << triggerIndex.error().message;
  const auto executionFailure =
      triggerIndex.value()->replaceEntry("result-boundary", entry);
  ASSERT_FALSE(executionFailure.ok());
  EXPECT_NE(executionFailure.error().message.find("Unable to write"),
            std::string::npos);
}

TEST_F(ResultStoreFixture, cachedSummaryMarksMissingSnapshotDataUnavailable) {
  auto store = bte::results::ResultStore::open(root_ / "MissingSnapshotCatalog",
                                               root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto initial = store.value()->list();
  ASSERT_TRUE(initial.ok()) << initial.error().message;
  ASSERT_EQ(initial.value().size(), 1U);
  ASSERT_TRUE(initial.value().front().available);
  std::filesystem::remove_all(root_ / "Data" / "Snapshots" /
                              selection_.snapshotId);

  const auto refreshed = store.value()->list();
  ASSERT_TRUE(refreshed.ok()) << refreshed.error().message;
  ASSERT_EQ(refreshed.value().size(), 1U);
  EXPECT_FALSE(refreshed.value().front().available);
  EXPECT_FALSE(refreshed.value().front().unavailableReason.empty());
}

TEST_F(ResultStoreFixture,
       delayedFaultInjectionExercisesFinalizationValidationAndCatalogStages) {
  using bte::results::testing::FailurePoint;
  const std::vector<std::pair<FailurePoint, std::uint32_t>> faultCounts{
      {FailurePoint::databaseOpen, 2},
      {FailurePoint::sqlExecution, 3},
      {FailurePoint::statementPreparation, 10},
      {FailurePoint::textBinding, 4},
      {FailurePoint::integerBinding, 4},
      {FailurePoint::optionalIntegerBinding, 2},
      {FailurePoint::statementExecution, 3},
  };
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      const auto suffix = std::to_string(static_cast<int>(point)) + "-" +
                          std::to_string(occurrence);
      auto store = bte::results::ResultStore::open(
          root_ / ("FinalizeStage-" + suffix), root_ / "Data");
      ASSERT_TRUE(store.ok()) << suffix;
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok()) << suffix;
      ASSERT_TRUE(writer.value()->append(records()).ok()) << suffix;
      bte::results::testing::failAfter(point, occurrence);
      const auto finalized = writer.value()->finalizeAndPromote(
          bte::results::RunStatus::completed,
          {.finalEquityMicrodollars = 100'009'900'000,
           .pnlMicrodollars = 9'900});
      EXPECT_FALSE(finalized.ok()) << suffix;
      bte::results::testing::clearFailure();
    }
  }
}

TEST_F(ResultStoreFixture,
       delayedFaultInjectionExercisesInterruptedRecoveryStages) {
  using bte::results::testing::FailurePoint;
  const std::vector<std::pair<FailurePoint, std::uint32_t>> faultCounts{
      {FailurePoint::databaseOpen, 4},
      {FailurePoint::sqlExecution, 6},
      {FailurePoint::statementPreparation, 17},
      {FailurePoint::textBinding, 2},
      {FailurePoint::integerBinding, 2},
      {FailurePoint::statementExecution, 1},
  };
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      const auto suffix = std::to_string(static_cast<int>(point)) + "-" +
                          std::to_string(occurrence);
      const auto storeRoot = root_ / ("RecoveryStage-" + suffix);
      {
        auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
        ASSERT_TRUE(store.ok()) << suffix;
        auto writer = store.value()->begin(descriptor());
        ASSERT_TRUE(writer.ok()) << suffix;
        ASSERT_TRUE(writer.value()->append(records()).ok()) << suffix;
      }
      bte::results::testing::failAfter(point, occurrence);
      auto recovered =
          bte::results::ResultStore::open(storeRoot, root_ / "Data");
      EXPECT_FALSE(bte::results::testing::failurePending()) << suffix;
      if (!recovered.ok()) {
        EXPECT_TRUE(recovered.error().code == bte::core::ErrorCode::internal ||
                    recovered.error().code ==
                        bte::core::ErrorCode::schemaMismatch)
            << suffix;
        recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
        ASSERT_TRUE(recovered.ok()) << suffix;
      }
      if (!recovered.value()->recoveryNotices().empty()) {
        EXPECT_TRUE(std::filesystem::exists(storeRoot / "Staging"));
        recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
        ASSERT_TRUE(recovered.ok()) << suffix;
        EXPECT_TRUE(recovered.value()->recoveryNotices().empty()) << suffix;
      }
      const auto resultArtifactCount = [](const std::filesystem::path &path) {
        return std::ranges::count_if(
            std::filesystem::directory_iterator{path}, [](const auto &entry) {
              return entry.path().extension() == ".bteresult";
            });
      };
      EXPECT_EQ(resultArtifactCount(storeRoot / "Staging"), 0) << suffix;
      EXPECT_EQ(resultArtifactCount(storeRoot / "Drafts") +
                    resultArtifactCount(storeRoot / "Quarantine"),
                1)
          << suffix;
      bte::results::testing::clearFailure();
    }
  }
}

TEST_F(ResultStoreFixture,
       delayedFaultInjectionExercisesImportIdentityAndCatalogStages) {
  using bte::results::testing::FailurePoint;
  auto sourceStore =
      bte::results::ResultStore::open(root_ / "SourceStore", root_ / "Data");
  ASSERT_TRUE(sourceStore.ok());
  auto writer = sourceStore.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto source = root_ / "SourceStore" / "Results" /
                      (finalized.value().resultId + ".bteresult");
  const std::vector<std::pair<FailurePoint, std::uint32_t>> faultCounts{
      {FailurePoint::databaseOpen, 4},
      {FailurePoint::sqlExecution, 1},
      {FailurePoint::statementPreparation, 16},
      {FailurePoint::textBinding, 3},
      {FailurePoint::integerBinding, 3},
      {FailurePoint::statementExecution, 2},
  };
  for (const auto &[point, count] : faultCounts) {
    for (std::uint32_t occurrence = 0; occurrence < count; ++occurrence) {
      const auto suffix = std::to_string(static_cast<int>(point)) + "-" +
                          std::to_string(occurrence);
      auto destination = bte::results::ResultStore::open(
          root_ / ("ImportStage-" + suffix), root_ / "Data");
      ASSERT_TRUE(destination.ok()) << suffix;
      bte::results::testing::failAfter(point, occurrence);
      const auto imported = destination.value()->importResult(source);
      EXPECT_FALSE(imported.ok()) << suffix;
      bte::results::testing::clearFailure();
    }
  }
  EXPECT_TRUE(std::filesystem::exists(source));
}

TEST_F(ResultStoreFixture,
       recoveryPreservesArtifactsAndReportsRetentionFaults) {
  const auto prepareInterrupted = [&](const std::filesystem::path &storeRoot,
                                      const bool withRecords) {
    std::string resultId;
    {
      auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
      EXPECT_TRUE(store.ok());
      auto writer = store.value()->begin(descriptor());
      EXPECT_TRUE(writer.ok());
      resultId = writer.value()->resultId();
      EXPECT_EQ(writer.value()->dataProfile(), "vendorExtendedHours");
      if (withRecords) {
        EXPECT_TRUE(writer.value()->append(records()).ok());
      }
    }
    return resultId;
  };

  const auto quarantineRoot = root_ / "QuarantineCollision";
  const auto emptyId = prepareInterrupted(quarantineRoot, false);
  const auto collision =
      quarantineRoot / "Quarantine" / (emptyId + ".bteresult");
  std::filesystem::create_directories(collision);
  std::ofstream child{collision / "child"};
  child << "blocks rename";
  child.close();
  auto zeroRecovered =
      bte::results::ResultStore::open(quarantineRoot, root_ / "Data");
  ASSERT_TRUE(zeroRecovered.ok());
  EXPECT_TRUE(std::filesystem::exists(quarantineRoot / "Drafts" /
                                      (emptyId + ".bteresult")));
  EXPECT_TRUE(std::filesystem::exists(collision / "child"));

  const auto promotionRoot = root_ / "RecoveryPromotionFault";
  const auto promotionId = prepareInterrupted(promotionRoot, true);
  std::filesystem::remove_all(promotionRoot / "Drafts");
  std::ofstream blocked{promotionRoot / "Drafts"};
  blocked << "not a directory";
  blocked.close();
  EXPECT_FALSE(
      bte::results::ResultStore::open(promotionRoot, root_ / "Data").ok());
  EXPECT_TRUE(std::filesystem::exists(promotionRoot / "Staging" /
                                      (promotionId + ".bteresult")));

  for (const auto point : {
           bte::data::testing::RetentionFailurePoint::databaseOpen,
           bte::data::testing::RetentionFailurePoint::boundPreparation,
       }) {
    const auto storeRoot = root_ / ("RecoveryRetention-" +
                                    std::to_string(static_cast<int>(point)));
    const auto resultId = prepareInterrupted(storeRoot, true);
    bte::data::testing::failRetentionAfter(point);
    auto preserved = bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(preserved.ok());
    bte::data::testing::clearRetentionFailure();
    ASSERT_EQ(preserved.value()->recoveryNotices().size(), 1U);
    EXPECT_EQ(preserved.value()->recoveryNotices().front().reason,
              bte::results::ResultRecoveryReason::missingReferences);
    EXPECT_TRUE(std::filesystem::exists(storeRoot / "Staging" /
                                        (resultId + ".bteresult")));
    EXPECT_FALSE(std::filesystem::exists(storeRoot / "Drafts" /
                                         (resultId + ".bteresult")));
  }
}

TEST_F(ResultStoreFixture, appendCatalogAndRetentionFaultsRemainStructured) {
  auto store =
      bte::results::ResultStore::open(root_ / "ResultsStore", root_ / "Data");
  ASSERT_TRUE(store.ok());
  const auto batch = records();
  auto splitWriter = store.value()->begin(descriptor());
  ASSERT_TRUE(splitWriter.ok());
  ASSERT_TRUE(splitWriter.value()->append({batch.front()}).ok());
  ASSERT_TRUE(splitWriter.value()
                  ->append(std::vector<bte::results::CanonicalRecord>{
                      batch.begin() + 1, batch.end()})
                  .ok());

  auto commitWriter = store.value()->begin(descriptor());
  ASSERT_TRUE(commitWriter.ok());
  bte::results::testing::failAfter(
      bte::results::testing::FailurePoint::sqlExecution, 1);
  EXPECT_FALSE(commitWriter.value()->append(records()).ok());
  bte::results::testing::clearFailure();

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::databaseOpen);
  EXPECT_FALSE(store.value()->begin(descriptor()).ok());
  bte::results::testing::clearFailure();
  EXPECT_FALSE(store.value()->restore(std::string(32, 'e')).ok());

  for (const auto point : {
           bte::results::testing::FailurePoint::databaseOpen,
           bte::results::testing::FailurePoint::statementPreparation,
           bte::results::testing::FailurePoint::textBinding,
           bte::results::testing::FailurePoint::statementExecution,
       }) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    ASSERT_TRUE(writer.value()->append(records()).ok());
    auto finalized = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
    ASSERT_TRUE(finalized.ok());
    bte::results::testing::failNext(point);
    EXPECT_FALSE(store.value()->moveToTrash(finalized.value().resultId).ok());
    bte::results::testing::clearFailure();
  }

  for (const auto point : {
           bte::data::testing::RetentionFailurePoint::databaseOpen,
           bte::data::testing::RetentionFailurePoint::boundPreparation,
       }) {
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    ASSERT_TRUE(writer.value()->append(records()).ok());
    bte::data::testing::failRetentionAfter(point);
    EXPECT_FALSE(
        writer.value()
            ->finalizeAndPromote(bte::results::RunStatus::completed,
                                 {.finalEquityMicrodollars = 100'009'900'000,
                                  .pnlMicrodollars = 9'900})
            .ok());
    bte::data::testing::clearRetentionFailure();
  }
}

TEST_F(ResultStoreFixture, importAndPurgeSurfaceFilesystemAndRetentionFaults) {
  auto sourceStore =
      bte::results::ResultStore::open(root_ / "SourceStore", root_ / "Data");
  ASSERT_TRUE(sourceStore.ok());
  auto writer = sourceStore.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto source = root_ / "SourceStore" / "Results" /
                      (finalized.value().resultId + ".bteresult");

  for (const auto leaf : {"Staging", "Results"}) {
    const auto storeRoot = root_ / (std::string{"Import"} + leaf + "Fault");
    auto destination =
        bte::results::ResultStore::open(storeRoot, root_ / "Data");
    ASSERT_TRUE(destination.ok());
    std::filesystem::remove_all(storeRoot / leaf);
    std::ofstream blocked{storeRoot / leaf};
    blocked << "not a directory";
    blocked.close();
    EXPECT_FALSE(destination.value()->importResult(source).ok());
  }
  for (const auto point : {
           bte::data::testing::RetentionFailurePoint::databaseOpen,
           bte::data::testing::RetentionFailurePoint::boundPreparation,
       }) {
    auto destination = bte::results::ResultStore::open(
        root_ / ("ImportRetention-" + std::to_string(static_cast<int>(point))),
        root_ / "Data");
    ASSERT_TRUE(destination.ok());
    bte::data::testing::failRetentionAfter(point);
    EXPECT_FALSE(destination.value()->importResult(source).ok());
    bte::data::testing::clearRetentionFailure();
  }

  ASSERT_TRUE(
      sourceStore.value()->moveToTrash(finalized.value().resultId).ok());
  bte::data::testing::failRetentionAfter(
      bte::data::testing::RetentionFailurePoint::databaseOpen);
  const auto failedPurge =
      sourceStore.value()->purge(finalized.value().resultId);
  EXPECT_FALSE(failedPurge.ok());
  bte::data::testing::clearRetentionFailure();
  EXPECT_TRUE(
      std::filesystem::exists(root_ / "SourceStore" / "Trash" /
                              (finalized.value().resultId + ".bteresult")));
  const auto stillPinned =
      bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(stillPinned.ok()) << stillPinned.error().message;
  std::vector<std::string> segmentIds;
  for (const auto &span : descriptor().dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  const auto reacquired =
      stillPinned.value()->acquire(finalized.value().resultId, segmentIds);
  ASSERT_TRUE(reacquired.ok()) << reacquired.error().message;
  EXPECT_EQ(reacquired.value(), 0U);
}

TEST_F(ResultStoreFixture, openRollsBackAnInterruptedPurge) {
  const auto storeRoot = root_ / "InterruptedPurge";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  ASSERT_TRUE(store.value()->moveToTrash(finalized.value().resultId).ok());

  const auto trashPath =
      storeRoot / "Trash" / (finalized.value().resultId + ".bteresult");
  const auto purgingPath = storeRoot / "Staging" /
                           (finalized.value().resultId + ".purging.bteresult");
  std::filesystem::rename(trashPath, purgingPath);
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  ASSERT_TRUE(retention.value()->release(finalized.value().resultId).ok());

  auto recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_TRUE(std::filesystem::exists(trashPath));
  EXPECT_FALSE(std::filesystem::exists(purgingPath));
  EXPECT_FALSE(std::filesystem::exists(
      storeRoot / "Results" / (finalized.value().resultId + ".bteresult")));

  std::vector<std::string> segmentIds;
  for (const auto &span : descriptor().dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
    EXPECT_TRUE(std::filesystem::exists(root_ / "Data" / "Segments" /
                                        (span.segmentId + ".btedata")));
  }
  auto activeRetention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(activeRetention.ok());
  const auto reacquired =
      activeRetention.value()->acquire(finalized.value().resultId, segmentIds);
  ASSERT_TRUE(reacquired.ok());
  EXPECT_EQ(reacquired.value(), 0U);
}

TEST_F(ResultStoreFixture, openRollsBackAnInterruptedDraftDiscard) {
  const auto storeRoot = root_ / "InterruptedDraftDiscard";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());

  const auto draftPath =
      storeRoot / "Drafts" / (finalized.value().resultId + ".bteresult");
  const auto discardingPath =
      storeRoot / "Staging" /
      (finalized.value().resultId + ".discarding.bteresult");
  std::filesystem::rename(draftPath, discardingPath);
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  ASSERT_TRUE(retention.value()->release(finalized.value().resultId).ok());

  auto recovered = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(recovered.ok()) << recovered.error().message;
  EXPECT_TRUE(std::filesystem::exists(draftPath));
  EXPECT_FALSE(std::filesystem::exists(discardingPath));
  const auto drafts = recovered.value()->listDrafts();
  ASSERT_TRUE(drafts.ok());
  ASSERT_EQ(drafts.value().size(), 1U);
  EXPECT_EQ(drafts.value().front().resultId, finalized.value().resultId);

  std::vector<std::string> segmentIds;
  for (const auto &span : descriptor().dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  auto activeRetention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(activeRetention.ok());
  const auto reacquired =
      activeRetention.value()->acquire(finalized.value().resultId, segmentIds);
  ASSERT_TRUE(reacquired.ok());
  EXPECT_EQ(reacquired.value(), 0U);
}

TEST_F(ResultStoreFixture, draftListingAndActionsKeepCorruptArtifactsIsolated) {
  const auto storeRoot = root_ / "CorruptDrafts";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  const auto corruptId = std::string(32, 'a');
  const auto corruptPath = storeRoot / "Drafts" / (corruptId + ".bteresult");
  std::ofstream corrupt{corruptPath};
  corrupt << "not a Result database";
  corrupt.close();
  std::ofstream ignored{storeRoot / "Drafts" / "ignore.txt"};
  ignored << "not a Result artifact";
  ignored.close();

  const auto listed = store.value()->listDrafts();
  ASSERT_TRUE(listed.ok()) << listed.error().message;
  ASSERT_EQ(listed.value().size(), 1U);
  EXPECT_EQ(listed.value().front().resultId, corruptId);
  EXPECT_FALSE(listed.value().front().available);
  EXPECT_FALSE(listed.value().front().unavailableReason.empty());
  EXPECT_FALSE(store.value()->publishDraft(corruptId).ok());
  EXPECT_FALSE(store.value()->discardDraft(corruptId).ok());
  EXPECT_TRUE(std::filesystem::exists(corruptPath));

  EXPECT_EQ(store.value()->publishDraft("invalid").error().code,
            bte::core::ErrorCode::invalidArgument);
  EXPECT_EQ(store.value()->discardDraft("invalid").error().code,
            bte::core::ErrorCode::invalidArgument);
  EXPECT_EQ(store.value()->publishDraft(std::string(32, 'b')).error().code,
            bte::core::ErrorCode::notFound);
  EXPECT_EQ(store.value()->discardDraft(std::string(32, 'b')).error().code,
            bte::core::ErrorCode::notFound);
}

TEST_F(ResultStoreFixture, trashListingSupportsRecoverableResults) {
  const auto storeRoot = root_ / "TrashListing";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  ASSERT_TRUE(store.value()->moveToTrash(finalized.value().resultId).ok());

  const auto active = store.value()->list();
  const auto trash = store.value()->listTrash();
  ASSERT_TRUE(active.ok());
  ASSERT_TRUE(trash.ok());
  EXPECT_TRUE(active.value().empty());
  ASSERT_EQ(trash.value().size(), 1U);
  EXPECT_EQ(trash.value().front().resultId, finalized.value().resultId);
  EXPECT_EQ(trash.value().front().canonicalResultHash,
            finalized.value().canonicalResultHash);
  EXPECT_TRUE(trash.value().front().available);

  ASSERT_TRUE(store.value()->restore(finalized.value().resultId).ok());
  const auto restoredTrash = store.value()->listTrash();
  ASSERT_TRUE(restoredTrash.ok());
  EXPECT_TRUE(restoredTrash.value().empty());
}

TEST_F(ResultStoreFixture, trashListingIsolatesCorruptFilesAndCancellation) {
  const auto storeRoot = root_ / "UnreadableTrash";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  const auto corruptId = std::string(32, 'b');
  const auto corruptPath = storeRoot / "Trash" / (corruptId + ".bteresult");
  std::ofstream corrupt{corruptPath};
  corrupt << "not a Result database";
  corrupt.close();

  const auto listed = store.value()->listTrash();
  ASSERT_TRUE(listed.ok());
  ASSERT_EQ(listed.value().size(), 1U);
  EXPECT_EQ(listed.value().front().resultId, corruptId);
  EXPECT_FALSE(listed.value().front().available);
  EXPECT_FALSE(listed.value().front().unavailableReason.empty());

  bte::core::CancellationSource cancelled;
  cancelled.requestCancellation();
  const auto interrupted = store.value()->listTrash(cancelled.token());
  ASSERT_FALSE(interrupted.ok());
  EXPECT_EQ(interrupted.error().code, bte::core::ErrorCode::cancelled);
}

TEST_F(ResultStoreFixture, draftListingReportsDirectoryFailures) {
  const auto storeRoot = root_ / "UnreadableDrafts";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  std::filesystem::remove(storeRoot / "Drafts");
  std::ofstream blocked{storeRoot / "Drafts"};
  blocked << "not a directory";
  blocked.close();
  const auto listed = store.value()->listDrafts();
  ASSERT_FALSE(listed.ok());
  EXPECT_EQ(listed.error().code, bte::core::ErrorCode::internal);
}

TEST_F(ResultStoreFixture,
       draftDiscardRetentionFailureRestoresArtifactAndAllowsRetry) {
  const auto storeRoot = root_ / "RetryableDiscard";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  const auto resultId = writer.value()->resultId();
  ASSERT_TRUE(writer.value()->append(records()).ok());
  ASSERT_TRUE(writer.value()
                  ->finalizeDraft(bte::results::RunStatus::completed,
                                  {.finalEquityMicrodollars = 100'009'900'000,
                                   .pnlMicrodollars = 9'900})
                  .ok());
  const auto draftPath = storeRoot / "Drafts" / (resultId + ".bteresult");
  for (const auto point : {
           bte::data::testing::RetentionFailurePoint::databaseOpen,
           bte::data::testing::RetentionFailurePoint::boundPreparation,
       }) {
    bte::data::testing::failRetentionAfter(point);
    const auto failed = store.value()->discardDraft(resultId);
    bte::data::testing::clearRetentionFailure();
    EXPECT_FALSE(failed.ok());
    EXPECT_TRUE(std::filesystem::exists(draftPath));
    EXPECT_FALSE(std::filesystem::exists(storeRoot / "Staging" /
                                         (resultId + ".discarding.bteresult")));
  }
  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::draftDiscardRemoval);
  const auto failedRemoval = store.value()->discardDraft(resultId);
  bte::results::testing::clearFailure();
  EXPECT_FALSE(failedRemoval.ok());
  EXPECT_TRUE(std::filesystem::exists(draftPath));
  EXPECT_FALSE(std::filesystem::exists(storeRoot / "Staging" /
                                       (resultId + ".discarding.bteresult")));
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  std::vector<std::string> segmentIds;
  for (const auto &span : descriptor().dataSelection.spans) {
    segmentIds.push_back(span.segmentId);
  }
  const auto alreadyRetained = retention.value()->acquire(resultId, segmentIds);
  ASSERT_TRUE(alreadyRetained.ok());
  EXPECT_EQ(alreadyRetained.value(), 0U);
  ASSERT_TRUE(store.value()->discardDraft(resultId).ok());
  EXPECT_FALSE(std::filesystem::exists(draftPath));
}

TEST_F(ResultStoreFixture,
       interruptedDraftDiscardRejectsMismatchedFilenameIdentity) {
  const auto storeRoot = root_ / "MismatchedDiscard";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto incorrectId = std::string(32, 'f');
  const auto staged =
      storeRoot / "Staging" / (incorrectId + ".discarding.bteresult");
  std::filesystem::rename(storeRoot / "Drafts" /
                              (finalized.value().resultId + ".bteresult"),
                          staged);
  const auto recovered =
      bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(recovered.ok());
  EXPECT_FALSE(recovered.value()->recoveryNotices().empty());
  EXPECT_TRUE(std::ranges::any_of(
      recovered.value()->recoveryNotices(), [&](const auto &notice) {
        return notice.resultId == incorrectId &&
               notice.reason ==
                   bte::results::ResultRecoveryReason::legacyUnleased;
      }));
  EXPECT_TRUE(std::filesystem::exists(staged));
}

TEST_F(ResultStoreFixture,
       publicationAndDiscardFailClosedOnFilesystemAndCatalogFaults) {
  const auto storeRoot = root_ / "DraftActionFaults";
  auto store = bte::results::ResultStore::open(storeRoot, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeDraft(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto resultId = finalized.value().resultId;
  const auto draftPath = storeRoot / "Drafts" / (resultId + ".bteresult");

  const auto blockedStage =
      storeRoot / "Staging" / (resultId + ".discarding.bteresult");
  std::filesystem::create_directory(blockedStage);
  EXPECT_FALSE(store.value()->discardDraft(resultId).ok());
  EXPECT_TRUE(std::filesystem::exists(draftPath));
  std::filesystem::remove(blockedStage);

  bte::results::testing::failNext(
      bte::results::testing::FailurePoint::draftPromotionMove);
  const auto failedMove = store.value()->publishDraft(resultId);
  bte::results::testing::clearFailure();
  EXPECT_FALSE(failedMove.ok());
  EXPECT_TRUE(std::filesystem::exists(draftPath));
  const auto catalogAfterMoveFailure = store.value()->list();
  ASSERT_TRUE(catalogAfterMoveFailure.ok());
  EXPECT_TRUE(catalogAfterMoveFailure.value().empty());

  bte::results::testing::failAfter(
      bte::results::testing::FailurePoint::databaseOpen, 1);
  const auto failed = store.value()->publishDraft(resultId);
  bte::results::testing::clearFailure();
  EXPECT_FALSE(failed.ok());
  EXPECT_TRUE(std::filesystem::exists(draftPath));

  ASSERT_TRUE(store.value()->publishDraft(resultId).ok());
  const auto resultPath = storeRoot / "Results" / (resultId + ".bteresult");
  std::ofstream corrupt{resultPath, std::ios::trunc};
  corrupt << "damaged published result";
  corrupt.close();
  EXPECT_FALSE(store.value()->publishDraft(resultId).ok());
}

TEST_F(ResultStoreFixture, beginPinsSourcesBeforeAnyWriterCanBeRecovered) {
  auto store = bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  auto pinned = retention.value()->references(writer.value()->resultId());
  ASSERT_TRUE(pinned.ok());
  std::vector<std::string> expected;
  for (const auto &span : descriptor().dataSelection.spans) {
    expected.push_back(span.segmentId);
  }
  std::ranges::sort(expected);
  EXPECT_EQ(pinned.value(), expected);
  const auto lease =
      root_ / "Store" / "Leases" / (writer.value()->resultId() + ".sqlite3");
  EXPECT_TRUE(std::filesystem::is_regular_file(lease));
  auto observer =
      bte::results::ResultStore::open(root_ / "Store", root_ / "Data");
  ASSERT_TRUE(observer.ok());
  EXPECT_TRUE(observer.value()->recoveryNotices().empty());
  EXPECT_TRUE(observer.value()->listDrafts().value().empty());
}

TEST_F(ResultStoreFixture, initializationAndImportPinFailuresExposeNoArtifact) {
  auto source =
      bte::results::ResultStore::open(root_ / "SourceStore", root_ / "Data");
  ASSERT_TRUE(source.ok());
  auto writer = source.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  const auto sourceFile = root_ / "SourceStore" / "Results" /
                          (finalized.value().resultId + ".bteresult");
  for (const auto point :
       {bte::data::testing::RetentionFailurePoint::databaseOpen,
        bte::data::testing::RetentionFailurePoint::boundPreparation}) {
    for (const auto importing : {false, true}) {
      const auto directory =
          root_ / ("PinFailure-" + std::to_string(static_cast<int>(point)) +
                   (importing ? "Import" : "Begin"));
      auto destination =
          bte::results::ResultStore::open(directory, root_ / "Data");
      ASSERT_TRUE(destination.ok());
      bte::data::testing::failRetentionAfter(point);
      if (importing) {
        EXPECT_FALSE(destination.value()->importResult(sourceFile).ok());
      } else {
        EXPECT_FALSE(destination.value()->begin(descriptor()).ok());
      }
      bte::data::testing::clearRetentionFailure();
      for (const auto *leaf : {"Staging", "Drafts", "Results", "Trash"}) {
        EXPECT_TRUE(std::filesystem::is_empty(directory / leaf));
      }
    }
  }
  EXPECT_TRUE(source.value()->openResult(finalized.value().resultId).ok());
}

TEST_F(ResultStoreFixture,
       legacyUnleasedArtifactsRemainByteIdenticalBesideSavedResults) {
  const auto directory = root_ / "Store";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  ASSERT_TRUE(
      writer.value()
          ->finalizeAndPromote(bte::results::RunStatus::completed,
                               {.finalEquityMicrodollars = 100'009'900'000,
                                .pnlMicrodollars = 9'900})
          .ok());
  for (const auto &[id, suffix] :
       std::vector<std::pair<std::string, std::string>>{
           {std::string(32, 'a'), ".bteresult"},
           {std::string(32, 'b'), ".purging.bteresult"},
           {std::string(32, 'c'), ".discarding.bteresult"}}) {
    std::ofstream artifact{directory / "Staging" / (id + suffix)};
    artifact << "legacy partial payload";
  }
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto reopened = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(reopened.ok());
    ASSERT_EQ(reopened.value()->recoveryNotices().size(), 3U);
    for (const auto &notice : reopened.value()->recoveryNotices()) {
      EXPECT_EQ(notice.reason,
                bte::results::ResultRecoveryReason::legacyUnleased);
      EXPECT_FALSE(notice.diagnostic.empty());
      EXPECT_FALSE(std::filesystem::exists(directory / "Leases" /
                                           (notice.resultId + ".sqlite3")));
    }
    EXPECT_EQ(reopened.value()->list().value().size(), 1U);
    EXPECT_TRUE(reopened.value()->listDrafts().value().empty());
    for (const auto &entry :
         std::filesystem::directory_iterator{directory / "Staging"}) {
      std::ifstream input{entry.path()};
      std::string content;
      std::getline(input, content);
      EXPECT_EQ(content, "legacy partial payload") << entry.path();
    }
  }
}

TEST_F(ResultStoreFixture,
       recoveryPreservesMissingPinsAndRejectsIncompleteOrSkippedBars) {
  for (const auto mode : {0, 1, 2, 3}) {
    const auto directory = root_ / ("InvalidPrefix-" + std::to_string(mode));
    std::string id;
    {
      auto store = bte::results::ResultStore::open(directory, root_ / "Data");
      ASSERT_TRUE(store.ok());
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok());
      id = writer.value()->resultId();
      auto prefix = records();
      if (mode == 1) {
        prefix.pop_back();
      } else if (mode == 2) {
        prefix = {prefix.front()};
        prefix.front().timestamp = timestamp("2024-01-02 00:00:00+00:00");
      } else if (mode == 3) {
        prefix = {prefix.front(), prefix.front()};
        prefix.back().sequence = 1;
      }
      ASSERT_TRUE(writer.value()->append(prefix).ok());
    }
    if (mode == 0) {
      executeSql(root_ / "Data" / "References.sqlite3",
                 "DELETE FROM segment_references WHERE result_id='" + id + "'");
    }
    auto reopened = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(reopened.ok());
    ASSERT_EQ(reopened.value()->recoveryNotices().size(), 1U);
    EXPECT_EQ(reopened.value()->recoveryNotices().front().reason,
              mode == 0 ? bte::results::ResultRecoveryReason::missingReferences
                        : bte::results::ResultRecoveryReason::invalidPrefix);
    EXPECT_TRUE(
        std::filesystem::exists(directory / "Staging" / (id + ".bteresult")));
    EXPECT_TRUE(reopened.value()->listDrafts().value().empty());
  }
}

TEST_F(ResultStoreFixture, recoveryPreservesDuplicateIdentityArtifacts) {
  const auto directory = root_ / "DuplicateRecovery";
  std::string id;
  std::filesystem::path stagingPath;
  std::filesystem::path draftPath;
  {
    auto store = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    id = writer.value()->resultId();
    ASSERT_TRUE(writer.value()->append(records()).ok());
    stagingPath = directory / "Staging" / (id + ".bteresult");
    draftPath = directory / "Drafts" / (id + ".bteresult");
  }
  const auto stagingBytes = [&] {
    std::ifstream input{stagingPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();
  {
    std::ofstream duplicate{draftPath, std::ios::binary};
    duplicate << "unrelated duplicate identity artifact";
  }
  const auto draftBytes = [&] {
    std::ifstream input{draftPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();

  auto reopened = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(reopened.ok());
  ASSERT_EQ(reopened.value()->recoveryNotices().size(), 1U);
  EXPECT_EQ(reopened.value()->recoveryNotices().front().resultId, id);
  EXPECT_EQ(reopened.value()->recoveryNotices().front().reason,
            bte::results::ResultRecoveryReason::invalidPrefix);
  const auto stagingAfter = [&] {
    std::ifstream input{stagingPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();
  const auto draftAfter = [&] {
    std::ifstream input{draftPath, std::ios::binary};
    return std::string{std::istreambuf_iterator<char>{input},
                       std::istreambuf_iterator<char>{}};
  }();
  EXPECT_EQ(stagingBytes, stagingAfter);
  EXPECT_EQ(draftBytes, draftAfter);
}

TEST_F(ResultStoreFixture,
       orphanInitializationPinsAreReportedAndTombstonesRemainQuiet) {
  const auto directory = root_ / "Store";
  std::string id;
  {
    auto store = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    id = writer.value()->resultId();
  }
  ASSERT_TRUE(
      std::filesystem::remove(directory / "Staging" / (id + ".bteresult")));
  auto reopened = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(reopened.ok());
  ASSERT_EQ(reopened.value()->recoveryNotices().size(), 1U);
  EXPECT_EQ(reopened.value()->recoveryNotices().front().reason,
            bte::results::ResultRecoveryReason::orphanedInitialization);
  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok());
  ASSERT_EQ(retention.value()->references(id).value().size(), 2U);
  ASSERT_TRUE(retention.value()->release(id).ok());
  reopened = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(reopened.ok());
  EXPECT_TRUE(reopened.value()->recoveryNotices().empty());
  EXPECT_TRUE(std::filesystem::is_regular_file(directory / "Leases" /
                                               (id + ".sqlite3")));
}

TEST_F(ResultStoreFixture,
       invalidLeaseIdentityVersionModeAndSchemaPreserveStaging) {
  for (const auto &[name, sql] :
       std::vector<std::pair<std::string, std::string>>{
           {"Identity", "UPDATE lease_identity SET result_id='wrong'"},
           {"Version", "UPDATE lease_identity SET protocol_version=2"},
           {"Mode", "PRAGMA journal_mode=WAL"},
           {"Schema", "DROP TABLE lease_identity"},
           {"Duplicate", "INSERT INTO lease_identity VALUES('extra',1)"}}) {
    const auto directory = root_ / name;
    std::string id;
    {
      auto store = bte::results::ResultStore::open(directory, root_ / "Data");
      ASSERT_TRUE(store.ok());
      auto writer = store.value()->begin(descriptor());
      ASSERT_TRUE(writer.ok());
      id = writer.value()->resultId();
    }
    executeSql(directory / "Leases" / (id + ".sqlite3"), sql);
    auto reopened = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(reopened.ok());
    ASSERT_EQ(reopened.value()->recoveryNotices().size(), 1U);
    EXPECT_EQ(reopened.value()->recoveryNotices().front().reason,
              bte::results::ResultRecoveryReason::invalidLease);
    EXPECT_TRUE(std::filesystem::is_regular_file(directory / "Staging" /
                                                 (id + ".bteresult")));
    EXPECT_TRUE(reopened.value()->listDrafts().value().empty());
  }
}

TEST_F(ResultStoreFixture,
       terminalTailAndMetadataCommitAtomicallyAcrossFailures) {
  for (const auto point :
       {bte::results::testing::FailurePoint::statementPreparation,
        bte::results::testing::FailurePoint::statementExecution,
        bte::results::testing::FailurePoint::sqlExecution}) {
    const auto directory =
        root_ / ("AtomicTail-" + std::to_string(static_cast<int>(point)));
    auto store = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok());
    auto writer = store.value()->begin(descriptor());
    ASSERT_TRUE(writer.ok());
    const auto canonical = records();
    ASSERT_TRUE(writer.value()->append({canonical.front()}).ok());
    const auto path =
        directory / "Staging" / (writer.value()->resultId() + ".bteresult");
    bte::results::testing::failAfter(
        point,
        point == bte::results::testing::FailurePoint::sqlExecution ? 1U : 0U);
    const auto tail =
        std::span<const bte::results::CanonicalRecord>{canonical}.subspan(1);
    const bte::results::FinalSummary summary{
        .finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900};
    EXPECT_FALSE(writer.value()
                     ->finalizeDraft(bte::results::RunStatus::completed,
                                     summary, "", tail)
                     .ok());
    bte::results::testing::clearFailure();
    EXPECT_EQ(queryInteger(path, "SELECT count(*) FROM canonical_records"), 1);
    EXPECT_EQ(queryInteger(path, "SELECT count(*) FROM summary"), 0);
    EXPECT_EQ(queryInteger(path, "SELECT status FROM result_meta"), 0);
    auto invalid = canonical.back();
    invalid.sequence = 0;
    EXPECT_FALSE(writer.value()
                     ->finalizeDraft(bte::results::RunStatus::completed,
                                     summary, "", {&invalid, 1})
                     .ok());
    ASSERT_TRUE(writer.value()
                    ->finalizeDraft(bte::results::RunStatus::completed, summary,
                                    "", tail)
                    .ok());
    ASSERT_TRUE(store.value()->publishDraft(writer.value()->resultId()).ok());
    const auto opened = store.value()->openResult(writer.value()->resultId());
    ASSERT_TRUE(opened.ok());
    EXPECT_EQ(opened.value().records, canonical);
    EXPECT_EQ(opened.value().summary, summary);
  }
}

TEST_F(ResultStoreFixture,
       schemaThreeTerminalStateInsertionRollsBackAtomically) {
  using bte::results::testing::FailurePoint;
  const std::vector<std::pair<FailurePoint, std::uint32_t>> failurePoints{
      {FailurePoint::statementPreparation, 1},
      {FailurePoint::integerBinding, 0},
      {FailurePoint::statementExecution, 1},
  };
  for (std::size_t index = 0; index < failurePoints.size(); ++index) {
    const auto directory =
        root_ / ("SchemaThreeTerminalState-" + std::to_string(index));
    auto store = bte::results::ResultStore::open(directory, root_ / "Data");
    ASSERT_TRUE(store.ok()) << store.error().message;
    auto writer = store.value()->begin(schemaThreeDescriptor());
    ASSERT_TRUE(writer.ok()) << writer.error().message;
    ASSERT_TRUE(writer.value()->append(records()).ok());
    const auto resultId = writer.value()->resultId();
    const auto stagingPath = directory / "Staging" / (resultId + ".bteresult");
    const bte::results::FinalSummary summary{.diagnosticsComplete = false};

    const auto &failure = failurePoints.at(index);
    const auto point = failure.first;
    const auto occurrencesToSkip = failure.second;
    bte::results::testing::failAfter(point, occurrencesToSkip);
    const auto failed = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::canceled, summary, "diagnostics-truncated");
    const auto injectionRemainsPending =
        bte::results::testing::failurePending();
    bte::results::testing::clearFailure();

    ASSERT_FALSE(failed.ok()) << index;
    EXPECT_EQ(failed.error().code, bte::core::ErrorCode::internal) << index;
    EXPECT_FALSE(injectionRemainsPending) << index;
    EXPECT_EQ(queryInteger(stagingPath, "SELECT count(*) FROM summary"), 0);
    EXPECT_EQ(queryInteger(stagingPath,
                           "SELECT count(*) FROM schema3_terminal_state"),
              0);
    EXPECT_EQ(queryInteger(stagingPath, "SELECT status FROM result_meta"), 0);

    const auto retried = writer.value()->finalizeAndPromote(
        bte::results::RunStatus::canceled, summary, "diagnostics-truncated");
    ASSERT_TRUE(retried.ok()) << retried.error().message;
    const auto opened = store.value()->openResult(resultId);
    ASSERT_TRUE(opened.ok()) << opened.error().message;
    EXPECT_EQ(opened.value().summary, summary);
    EXPECT_FALSE(opened.value().summary.diagnosticsComplete);
  }
}

TEST_F(ResultStoreFixture,
       everyLifecycleMutationReturnsBusyWithoutChangingArtifacts) {
  const auto directory = root_ / "Store";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  ASSERT_TRUE(writer.value()
                  ->finalizeDraft(bte::results::RunStatus::completed,
                                  {.finalEquityMicrodollars = 100'009'900'000,
                                   .pnlMicrodollars = 9'900})
                  .ok());
  const auto id = writer.value()->resultId();
  sqlite3 *raw = nullptr;
  ASSERT_EQ(
      sqlite3_open((directory / "Leases" / (id + ".sqlite3")).string().c_str(),
                   &raw),
      SQLITE_OK);
  const auto database =
      std::unique_ptr<sqlite3, decltype(&sqlite3_close)>{raw, &sqlite3_close};
  ASSERT_EQ(sqlite3_exec(database.get(), "BEGIN EXCLUSIVE", nullptr, nullptr,
                         nullptr),
            SQLITE_OK);
  for (const auto &operation :
       std::vector<std::function<bte::core::Result<void>()>>{
           [&] { return store.value()->discardDraft(id); },
           [&] { return store.value()->renameResult(id, "Busy"); },
           [&] { return store.value()->moveToTrash(id); },
           [&] { return store.value()->restore(id); },
           [&] { return store.value()->purge(id); }}) {
    const auto result = operation();
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.error().code, bte::core::ErrorCode::resourceBusy);
  }
  const auto published = store.value()->publishDraft(id);
  ASSERT_FALSE(published.ok());
  EXPECT_EQ(published.error().code, bte::core::ErrorCode::resourceBusy);
  EXPECT_TRUE(std::filesystem::is_regular_file(directory / "Drafts" /
                                               (id + ".bteresult")));
  std::string unexpectedStagingEntries;
  for (const auto &entry :
       std::filesystem::directory_iterator{directory / "Staging"}) {
    unexpectedStagingEntries += entry.path().filename().string() + " ";
  }
  EXPECT_TRUE(std::filesystem::is_empty(directory / "Staging"))
      << "unexpected Staging entries: " << unexpectedStagingEntries;
  EXPECT_TRUE(std::filesystem::is_empty(directory / "Results"));
  EXPECT_TRUE(std::filesystem::is_empty(directory / "Trash"));
}

TEST_F(ResultStoreFixture,
       legacyTerminalIdentityIsValidatedBeforeLeaseCreation) {
  const auto directory = root_ / "LegacyTerminal";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;

  const auto resultId = finalized.value().resultId;
  const auto resultPath = directory / "Results" / (resultId + ".bteresult");
  const auto leasePath = directory / "Leases" / (resultId + ".sqlite3");
  ASSERT_TRUE(std::filesystem::remove(leasePath));
  ASSERT_TRUE(store.value()->renameResult(resultId, "Legacy terminal").ok());
  EXPECT_TRUE(std::filesystem::is_regular_file(leasePath));
  const auto renamed = store.value()->openResult(resultId);
  ASSERT_TRUE(renamed.ok()) << renamed.error().message;
  EXPECT_EQ(renamed.value().displayName, "Legacy terminal");

  const auto mismatchedId = std::string(32, 'e');
  const auto mismatchedPath =
      directory / "Results" / (mismatchedId + ".bteresult");
  ASSERT_TRUE(std::filesystem::copy_file(resultPath, mismatchedPath));
  const auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok());
  const auto mismatched =
      std::ranges::find_if(catalog.value(), [&](const auto &item) {
        return item.resultId == mismatchedId;
      });
  ASSERT_NE(mismatched, catalog.value().end());
  EXPECT_FALSE(mismatched->available);
  EXPECT_FALSE(store.value()->openResult(mismatchedId).ok());
  EXPECT_FALSE(store.value()->openResultWithData(mismatchedId).ok());
  EXPECT_TRUE(store.value()->openResult(resultId).ok());
  const auto imported = store.value()->importResult(mismatchedPath);
  ASSERT_TRUE(imported.ok()) << imported.error().message;
  EXPECT_NE(imported.value().resultId, resultId);
  EXPECT_NE(imported.value().resultId, mismatchedId);
  EXPECT_TRUE(store.value()->openResult(imported.value().resultId).ok());
  const auto mismatch = store.value()->moveToTrash(mismatchedId);
  ASSERT_FALSE(mismatch.ok());
  EXPECT_EQ(mismatch.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_TRUE(std::filesystem::is_regular_file(mismatchedPath));
  EXPECT_FALSE(std::filesystem::exists(directory / "Leases" /
                                       (mismatchedId + ".sqlite3")));
}

TEST_F(ResultStoreFixture, mismatchedArtifactWithExistingLeaseCannotMutate) {
  const auto directory = root_ / "ExistingLeaseMismatch";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok());
  const auto makeResult = [&]() {
    auto writer = store.value()->begin(descriptor());
    if (!writer.ok() || !writer.value()->append(records()).ok()) {
      throw std::runtime_error{"Unable to create Result fixture"};
    }
    return writer.value()->finalizeAndPromote(
        bte::results::RunStatus::completed,
        {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  };
  const auto first = makeResult();
  const auto second = makeResult();
  ASSERT_TRUE(first.ok());
  ASSERT_TRUE(second.ok());
  const auto firstPath =
      directory / "Results" / (first.value().resultId + ".bteresult");
  const auto secondPath =
      directory / "Results" / (second.value().resultId + ".bteresult");
  ASSERT_TRUE(std::filesystem::copy_file(
      firstPath, secondPath,
      std::filesystem::copy_options::overwrite_existing));
  EXPECT_FALSE(
      store.value()->renameResult(second.value().resultId, "Changed").ok());
  EXPECT_FALSE(store.value()->moveToTrash(second.value().resultId).ok());
  EXPECT_TRUE(std::filesystem::exists(secondPath));
  EXPECT_TRUE(store.value()->openResult(first.value().resultId).ok());
}

TEST_F(ResultStoreFixture, catalogSkipsSelfReferentialSymlink) {
  const auto directory = root_ / "CatalogSymlink";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok());
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok());
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok());
  std::filesystem::create_symlink("Loop", directory / "Results" / "Loop");
  const auto catalog = store.value()->list();
  ASSERT_TRUE(catalog.ok());
  ASSERT_EQ(catalog.value().size(), 1U);
  EXPECT_EQ(catalog.value().front().resultId, finalized.value().resultId);
  EXPECT_TRUE(catalog.value().front().available);
}

TEST_F(ResultStoreFixture,
       invalidLeaseNamesAndUnreadableLeaseFilesRemainRecoveryNotices) {
  const auto directory = root_ / "InvalidLeaseArtifacts";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto invalidId = std::string{"INVALID-ID"};
  {
    std::ofstream staging{directory / "Staging" / (invalidId + ".bteresult")};
    staging << "legacy invalid identity";
    ASSERT_TRUE(staging.good());
    std::ofstream lease{directory / "Leases" / (invalidId + ".sqlite3")};
    lease << "invalid lease";
    ASSERT_TRUE(lease.good());
  }

  const auto unreadableId = std::string(32, 'f');
  const auto unreadableLease =
      directory / "Leases" / (unreadableId + ".sqlite3");
  ASSERT_TRUE(std::filesystem::create_directory(unreadableLease));
  {
    std::ofstream staging{directory / "Staging" /
                          (unreadableId + ".bteresult")};
    staging << "staging with unreadable lease";
    ASSERT_TRUE(staging.good());
  }

  const auto reopened =
      bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(reopened.ok()) << reopened.error().message;
  ASSERT_EQ(reopened.value()->recoveryNotices().size(), 2U);
  for (const auto &notice : reopened.value()->recoveryNotices()) {
    EXPECT_EQ(notice.reason, bte::results::ResultRecoveryReason::invalidLease);
  }
  EXPECT_TRUE(std::filesystem::is_regular_file(directory / "Staging" /
                                               (invalidId + ".bteresult")));
  EXPECT_TRUE(std::filesystem::is_regular_file(directory / "Staging" /
                                               (unreadableId + ".bteresult")));
}

TEST_F(ResultStoreFixture, existingLeaseIdentityIsSkippedDuringBegin) {
  const auto directory = root_ / "ExistingLease";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto occupiedId = std::string(32, 'a');
  std::ofstream occupiedLease{directory / "Leases" / (occupiedId + ".sqlite3")};
  ASSERT_TRUE(occupiedLease.good());
  occupiedLease << "lease identity is already owned";
  occupiedLease.close();

  bte::results::testing::forceNextResultId(occupiedId);
  const auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  EXPECT_NE(writer.value()->resultId(), occupiedId);
}

TEST_F(ResultStoreFixture, leaseInitializationFailureDoesNotPinOrStageResult) {
  const auto directory = root_ / "BlockedLeaseInitialization";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  std::filesystem::remove_all(directory / "Leases");
  std::ofstream blockedLeases{directory / "Leases"};
  ASSERT_TRUE(blockedLeases.good());
  blockedLeases << "not a directory";
  blockedLeases.close();

  const auto resultId = std::string(32, 'b');
  bte::results::testing::forceNextResultId(resultId);
  const auto writer = store.value()->begin(descriptor());
  ASSERT_FALSE(writer.ok());
  EXPECT_FALSE(std::filesystem::exists(directory / "Staging" /
                                       (resultId + ".bteresult")));

  auto retention = bte::data::SegmentRetentionStore::open(root_ / "Data");
  ASSERT_TRUE(retention.ok()) << retention.error().message;
  const auto references = retention.value()->references(resultId);
  ASSERT_TRUE(references.ok()) << references.error().message;
  EXPECT_TRUE(references.value().empty());
}

TEST_F(ResultStoreFixture,
       metadataWriteFailuresLeavePublishedResultNameUnchanged) {
  const auto directory = root_ / "MetadataWriteFailures";
  auto store = bte::results::ResultStore::open(directory, root_ / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  auto writer = store.value()->begin(descriptor());
  ASSERT_TRUE(writer.ok()) << writer.error().message;
  ASSERT_TRUE(writer.value()->append(records()).ok());
  const auto finalized = writer.value()->finalizeAndPromote(
      bte::results::RunStatus::completed,
      {.finalEquityMicrodollars = 100'009'900'000, .pnlMicrodollars = 9'900});
  ASSERT_TRUE(finalized.ok()) << finalized.error().message;
  const auto resultId = finalized.value().resultId;

  const auto expectFailedRename =
      [&](const bte::results::testing::FailurePoint point,
          const std::uint32_t skipped, const std::string &name) {
        bte::results::testing::failAfter(point, skipped);
        const auto renamed = store.value()->renameResult(resultId, name);
        const auto injected = !bte::results::testing::failurePending();
        bte::results::testing::clearFailure();
        EXPECT_TRUE(injected) << name;
        EXPECT_FALSE(renamed.ok()) << name;
        const auto opened = store.value()->openResult(resultId);
        ASSERT_TRUE(opened.ok()) << opened.error().message;
        EXPECT_NE(opened.value().displayName, name);
      };

  expectFailedRename(bte::results::testing::FailurePoint::databaseOpen, 1,
                     "database open failure");
  expectFailedRename(bte::results::testing::FailurePoint::sqlExecution, 0,
                     "transaction begin failure");
  expectFailedRename(bte::results::testing::FailurePoint::sqlExecution, 3,
                     "transaction commit failure");
  expectFailedRename(bte::results::testing::FailurePoint::textBinding, 0,
                     "display name binding failure");
  expectFailedRename(bte::results::testing::FailurePoint::statementExecution, 0,
                     "display name insert failure");

  auto preparationReachedEnd = false;
  for (std::uint32_t skipped = 0; skipped < 32; ++skipped) {
    bte::results::testing::failAfter(
        bte::results::testing::FailurePoint::statementPreparation, skipped);
    const auto renamed = store.value()->renameResult(
        resultId, "preparation failure " + std::to_string(skipped));
    const auto injected = !bte::results::testing::failurePending();
    bte::results::testing::clearFailure();
    if (!injected) {
      ASSERT_TRUE(renamed.ok()) << renamed.error().message;
      preparationReachedEnd = true;
      break;
    }
    EXPECT_FALSE(renamed.ok()) << skipped;
  }
  EXPECT_TRUE(preparationReachedEnd);
}

TEST_F(ResultStoreFixture,
       verificationStoreRejectsMissingSymlinkedAndOversizedEvidence) {
  using bte::results::VerificationListEntry;
  using bte::results::VerificationStatus;

  const auto emptyRoot = bte::results::VerificationStore::open({});
  ASSERT_FALSE(emptyRoot.ok());
  EXPECT_EQ(emptyRoot.error().code, bte::core::ErrorCode::invalidArgument);

  const auto directory = root_ / "VerificationEvidenceReadFailures";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto invalidId = store.value()->load("not-a-verification-id");
  ASSERT_FALSE(invalidId.ok());
  EXPECT_EQ(invalidId.error().code, bte::core::ErrorCode::invalidArgument);

  const auto missingId = std::string(32, 'f');
  const auto missing = store.value()->load(missingId);
  ASSERT_FALSE(missing.ok());
  EXPECT_EQ(missing.error().code, bte::core::ErrorCode::notFound);

  const auto valid = store.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(valid.ok()) << valid.error().message;

#if defined(__APPLE__) || defined(__linux__)
  const auto symlinkId = std::string(32, 'b');
  const auto target = root_ / "VerificationEvidenceSymlinkTarget";
  {
    std::ofstream contents{target, std::ios::binary};
    ASSERT_TRUE(contents.is_open());
    contents << "preserve evidence target";
  }
  const auto symlinkPath =
      directory / "Verifications" / (symlinkId + ".bteverify");
  std::filesystem::create_symlink(target, symlinkPath);

  const auto symlinkRead = store.value()->load(symlinkId);
  ASSERT_FALSE(symlinkRead.ok());
  EXPECT_EQ(symlinkRead.error().code, bte::core::ErrorCode::schemaMismatch);
  EXPECT_TRUE(std::filesystem::is_symlink(symlinkPath));
  std::ifstream preservedTarget{target, std::ios::binary};
  ASSERT_TRUE(preservedTarget.is_open());
  const std::string preservedContents{
      std::istreambuf_iterator<char>{preservedTarget},
      std::istreambuf_iterator<char>{}};
  EXPECT_EQ(preservedContents, "preserve evidence target");
#endif

  const auto oversizedId = std::string(32, 'c');
  const auto oversizedPath =
      directory / "Verifications" / (oversizedId + ".bteverify");
  {
    std::ofstream oversized{oversizedPath, std::ios::binary};
    ASSERT_TRUE(oversized.is_open());
    const std::string bytes(64U * 1024U + 1U, 'x');
    oversized.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    ASSERT_TRUE(oversized.good());
  }

  const auto oversized = store.value()->load(oversizedId);
  ASSERT_FALSE(oversized.ok());
  EXPECT_EQ(oversized.error().code, bte::core::ErrorCode::schemaMismatch);

  const auto entries = store.value()->list();
  ASSERT_TRUE(entries.ok()) << entries.error().message;
  const auto validEntry =
      std::ranges::find(entries.value(), valid.value().verificationId,
                        &VerificationListEntry::verificationId);
  ASSERT_NE(validEntry, entries.value().end());
  ASSERT_TRUE(validEntry->evidence.has_value());
  EXPECT_EQ(validEntry->evidence->status, VerificationStatus::running);
  const auto oversizedEntry = std::ranges::find(
      entries.value(), oversizedId, &VerificationListEntry::verificationId);
  ASSERT_NE(oversizedEntry, entries.value().end());
  EXPECT_FALSE(oversizedEntry->evidence.has_value());
  EXPECT_FALSE(oversizedEntry->diagnostic.empty());
  EXPECT_TRUE(std::filesystem::is_regular_file(oversizedPath));
}

TEST_F(ResultStoreFixture,
       verificationAttemptFailureAndCancellationPreserveAssignedResultId) {
  using bte::results::FinalizedResult;
  using bte::results::RunStatus;
  using bte::results::VerificationAttempt;
  using bte::results::VerificationError;
  using bte::results::VerificationStatus;

  const auto directory = root_ / "VerificationAttemptTransitions";
  auto store = bte::results::VerificationStore::open(directory);
  ASSERT_TRUE(store.ok()) << store.error().message;

  const auto canceledBeforeAttempt =
      store.value()->create(schemaThreeDescriptor());
  ASSERT_TRUE(canceledBeforeAttempt.ok())
      << canceledBeforeAttempt.error().message;
  const auto canceledWithoutAttempt =
      store.value()->cancel(canceledBeforeAttempt.value().verificationId);
  ASSERT_TRUE(canceledWithoutAttempt.ok())
      << canceledWithoutAttempt.error().message;
  EXPECT_EQ(canceledWithoutAttempt.value().status,
            VerificationStatus::canceled);
  EXPECT_TRUE(canceledWithoutAttempt.value().attempts.empty());

  const auto descriptor = schemaThreeDescriptor();
  const auto evidence = store.value()->create(descriptor);
  ASSERT_TRUE(evidence.ok()) << evidence.error().message;
  const auto verificationId = evidence.value().verificationId;
  const auto validResult = FinalizedResult{
      .resultId = std::string(32, '1'),
      .canonicalResultHash = std::string(64, 'a'),
  };

  const auto invalidStatus = store.value()->completeAttempt(
      verificationId, descriptor, validResult, static_cast<RunStatus>(99));
  ASSERT_FALSE(invalidStatus.ok());
  EXPECT_EQ(invalidStatus.error().code, bte::core::ErrorCode::invalidArgument);

  const auto started = store.value()->beginAttempt(verificationId);
  ASSERT_TRUE(started.ok()) << started.error().message;
  const auto cancelWhileActive = store.value()->cancel(verificationId);
  ASSERT_FALSE(cancelWhileActive.ok());
  EXPECT_EQ(cancelWhileActive.error().code,
            bte::core::ErrorCode::invalidArgument);

  const auto assignedId = std::string(32, '2');
  const auto attached =
      store.value()->attachResultId(verificationId, assignedId);
  ASSERT_TRUE(attached.ok()) << attached.error().message;
  const auto conflictingFailure = store.value()->failAttempt(
      verificationId, "workerFailed", "worker stopped", std::string(32, '3'));
  ASSERT_FALSE(conflictingFailure.ok());
  EXPECT_EQ(conflictingFailure.error().code,
            bte::core::ErrorCode::invalidArgument);
  const auto conflictingCancellation = store.value()->cancelAttempt(
      verificationId, "cancel requested", std::string(32, '3'));
  ASSERT_FALSE(conflictingCancellation.ok());
  EXPECT_EQ(conflictingCancellation.error().code,
            bte::core::ErrorCode::invalidArgument);

  const auto stillActive = store.value()->load(verificationId);
  ASSERT_TRUE(stillActive.ok()) << stillActive.error().message;
  EXPECT_EQ(stillActive.value().status, VerificationStatus::running);
  ASSERT_EQ(stillActive.value().attempts.size(), 1U);
  EXPECT_EQ(stillActive.value().attempts.front().resultId, assignedId);
  EXPECT_FALSE(stillActive.value().attempts.front().error.has_value());

  const auto canceled = store.value()->cancelAttempt(verificationId, "");
  ASSERT_TRUE(canceled.ok()) << canceled.error().message;
  EXPECT_EQ(canceled.value().status, VerificationStatus::canceled);
  const VerificationAttempt expectedAttempt{
      .ordinal = 1,
      .resultId = assignedId,
      .terminalStatus = std::nullopt,
      .canonicalResultHash = std::nullopt,
      .error =
          VerificationError{
              .code = "canceled",
              .message = "Verification attempt was canceled",
          },
  };
  ASSERT_EQ(canceled.value().attempts.size(), 1U);
  EXPECT_EQ(canceled.value().attempts.front(), expectedAttempt);

  const auto rejectedRepeat =
      store.value()->failAttempt(verificationId, "workerFailed", "too late");
  ASSERT_FALSE(rejectedRepeat.ok());
  EXPECT_EQ(rejectedRepeat.error().code, bte::core::ErrorCode::invalidArgument);
  const auto persisted = store.value()->load(verificationId);
  ASSERT_TRUE(persisted.ok()) << persisted.error().message;
  ASSERT_EQ(persisted.value().attempts.size(), 1U);
  EXPECT_EQ(persisted.value().attempts.front(), expectedAttempt);
}

} // namespace

#pragma once

#include "Bte/Core/Result.h"

#include <sqlite3.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>

namespace bte::results::detail {

struct CatalogSummaryIndexEntry final {
  std::string artifactHash;
  std::string displayName;
  std::string canonicalHash;
  std::int64_t status = 0;
  std::int64_t savedUtcMillis = 0;
  std::string selectionJson;
  std::string selectionHash;
  std::string metadataJson;
  std::string metadataHash;
  std::string entryHash;
};

class ResultCatalogSummaryIndex final {
public:
  using EntryMap = std::unordered_map<std::string, CatalogSummaryIndexEntry>;

  explicit ResultCatalogSummaryIndex(
      std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database) noexcept;

  [[nodiscard]] static core::Result<std::unique_ptr<ResultCatalogSummaryIndex>>
  open(const std::filesystem::path &path);

  [[nodiscard]] EntryMap readEntries() const;
  [[nodiscard]] core::Result<void>
  replaceEntry(std::string_view resultId,
               const CatalogSummaryIndexEntry &entry) const;

private:
  std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_;
};

} // namespace bte::results::detail

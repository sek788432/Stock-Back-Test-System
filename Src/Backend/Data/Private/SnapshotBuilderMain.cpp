#include "Bte/Data/ReleaseSnapshot.h"

#include "Bte/Core/Result.h"

#include <algorithm> // IWYU pragma: keep
#include <charconv>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

constexpr auto usage = "Usage: bte_snapshot_builder [--profile <profile>] "
                       "[--rows-per-segment <count>] <source-dir> "
                       "<store-dir> <calendar-sha256> "
                       "<split-sha256> <symbol> [symbol...]";

} // namespace

int run(const int argc, char **argv) {
  const auto arguments = std::span{argv, static_cast<std::size_t>(argc)};
  auto firstArgument = std::size_t{1};
  auto profile = bte::data::SnapshotProfile::vendorExtendedHours;
  std::size_t rowsPerSegment = 512;
  while (arguments.size() > firstArgument &&
         std::string_view{arguments[firstArgument]}.starts_with("--")) {
    if (arguments.size() <= firstArgument + 1) {
      std::cerr << usage << '\n';
      return 2;
    }
    const std::string_view option{arguments[firstArgument]};
    const std::string_view value{arguments[firstArgument + 1]};
    if (option == "--profile") {
      const auto parsed = bte::data::parseSnapshotProfile(value);
      if (!parsed.has_value()) {
        std::cerr << "Unsupported snapshot profile\n";
        return 2;
      }
      profile = parsed.value();
    } else if (option == "--rows-per-segment") {
      const auto parsed = std::from_chars(
          value.data(), value.data() + value.size(), rowsPerSegment);
      if (parsed.ec != std::errc{} ||
          parsed.ptr != value.data() + value.size() || rowsPerSegment == 0 ||
          rowsPerSegment > 65'536) {
        std::cerr << "Invalid rows-per-segment\n";
        return 2;
      }
    } else {
      std::cerr << usage << '\n';
      return 2;
    }
    firstArgument += 2;
  }
  if (arguments.size() < firstArgument + 5) {
    std::cerr << usage << '\n';
    return 2;
  }

  std::vector<std::string> symbols;
  symbols.reserve(arguments.size() - firstArgument - 4);
  for (const auto *symbol : arguments.subspan(firstArgument + 4)) {
    symbols.emplace_back(symbol);
  }

  const auto result = bte::data::buildReleaseSnapshot({
      .sourceDirectory = std::filesystem::path{arguments[firstArgument]},
      .storeDirectory = std::filesystem::path{arguments[firstArgument + 1]},
      .symbols = std::move(symbols),
      .rowsPerSegment = rowsPerSegment,
      .calendarHash = arguments[firstArgument + 2],
      .splitManifestHash = arguments[firstArgument + 3],
      .profile = profile,
  });
  if (!result.ok()) {
    std::cerr << result.error().message << '\n';
    return 1;
  }
  if (profile == bte::data::SnapshotProfile::yahooRegularSession) {
    auto reader = bte::data::ReleaseSnapshotReader::open(
        std::filesystem::path{arguments[firstArgument + 1]},
        result.value().snapshotId);
    if (!reader.ok()) {
      std::cerr << reader.error().message << '\n';
      return 1;
    }
    std::cerr << reader.value()->researchWarning() << '\n';
  }
  std::cout << result.value().snapshotId << '\n';
  return 0;
}

// The command boundary is a last-resort exception firewall; domain and
// filesystem failures are returned as Result values. GCOVR_EXCL_START
int main(const int argc, char **argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
  } catch (...) {
    std::cerr << "Unexpected snapshot builder failure\n";
  }
  return 1;
}
// GCOVR_EXCL_STOP

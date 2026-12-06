#include "Bte/Data/ReleaseSnapshot.h"

#include "Bte/Core/Result.h"

#include <algorithm> // IWYU pragma: keep
#include <cstddef>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

constexpr auto usage =
    "Usage: bte_snapshot_builder [--profile <profile>] <source-dir> "
    "<store-dir> <calendar-sha256> "
    "<split-sha256> <symbol> [symbol...]";

} // namespace

int run(const int argc, char **argv) {
  const auto arguments = std::span{argv, static_cast<std::size_t>(argc)};
  auto firstArgument = std::size_t{1};
  auto profile = bte::data::SnapshotProfile::vendorExtendedHours;
  if (arguments.size() > firstArgument &&
      std::string_view{arguments[firstArgument]} == "--profile") {
    if (arguments.size() <= firstArgument + 1) {
      std::cerr << usage << '\n';
      return 2;
    }
    const auto parsedProfile = bte::data::parseSnapshotProfile(
        std::string_view{arguments[firstArgument + 1]});
    if (!parsedProfile.has_value()) {
      std::cerr << "Unsupported snapshot profile: "
                << arguments[firstArgument + 1] << '\n';
      return 2;
    }
    profile = parsedProfile.value();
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

#include "Bte/Bindings/ManualTradingStart.h"

#include "Bte/Core/Time.h"

#include <algorithm>
#include <chrono>
#include <random>
#include <vector>

namespace bte::bindings {
namespace {

using Day = std::chrono::sys_days;

struct EligibleDay final {
  Day date;
  std::size_t firstBarIndex = 0;
};

core::Result<std::vector<EligibleDay>>
eligibleDays(const std::span<const core::Bar> bars) {
  if (bars.size() < 2U) {
    return core::makeError(core::ErrorCode::dataUnavailable,
                           "No eligible start has a later executable bar");
  }

  std::vector<EligibleDay> days;
  auto previousDay = std::chrono::floor<std::chrono::days>(bars.front().ts);
  days.push_back({.date = previousDay, .firstBarIndex = 0});
  for (std::size_t index = 1; index < bars.size(); ++index) {
    const auto currentDay =
        std::chrono::floor<std::chrono::days>(bars[index].ts);
    if (currentDay != previousDay) {
      days.push_back({.date = currentDay, .firstBarIndex = index});
      previousDay = currentDay;
    }
  }

  std::erase_if(days, [&bars](const EligibleDay &day) {
    return day.firstBarIndex + 1U >= bars.size();
  });
  if (days.empty()) {
    return core::makeError(core::ErrorCode::dataUnavailable,
                           "No eligible start has a later executable bar");
  }
  return days;
}

ManualTradingStart toStart(const EligibleDay &day) {
  return {.barIndex = day.firstBarIndex,
          .utcDayOffset = day.date.time_since_epoch().count()};
}

} // namespace

core::Result<ManualTradingStart>
resolveManualTradingDate(const std::span<const core::Bar> bars,
                         const core::Timestamp requestedUtcDate) {
  if (std::chrono::floor<std::chrono::days>(requestedUtcDate) !=
      requestedUtcDate) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Requested Manual Trading date must be UTC midnight");
  }
  auto days = eligibleDays(bars);
  if (!days.ok()) {
    return days.error();
  }
  const auto matching = std::find_if(
      days.value().begin(), days.value().end(),
      [requestedUtcDate](const EligibleDay &day) {
        return day.date >= requestedUtcDate;
      });
  if (matching == days.value().end()) {
    return core::makeError(core::ErrorCode::dataUnavailable,
                           "No eligible start exists on or after the requested date");
  }
  return toStart(*matching);
}

core::Result<ManualTradingStart>
chooseRandomManualTradingDay(const std::span<const core::Bar> bars,
                             const std::uint64_t seed) {
  auto days = eligibleDays(bars);
  if (!days.ok()) {
    return days.error();
  }
  std::mt19937_64 generator{seed};
  std::uniform_int_distribution<std::size_t> choose{
      0U, days.value().size() - 1U};
  return toStart(days.value()[choose(generator)]);
}

} // namespace bte::bindings

#include "Bte/Bindings/ManualTradingStart.h"

#include "Bte/Core/Time.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Engine/Backtest.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <chrono>
#include <random>
#include <utility>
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

ManualTradingAccount toAccount(const engine::ManualTradingSnapshot &snapshot) {
  ManualTradingAccount account{
      .cashMicrodollars = snapshot.account.cashMicrodollars,
          .equityMicrodollars = snapshot.account.equityMicrodollars,
          .positionShares = snapshot.account.positionShares,
          .queuedQuantityShares = snapshot.queuedQuantityShares,
          .reservedCashMicrodollars = snapshot.reservedCashMicrodollars,
          .hasWorkingOrder = snapshot.hasWorkingOrder,
          .realizedPnlMicrodollars = snapshot.realizedPnlMicrodollars,
          .unrealizedPnlMicrodollars = snapshot.unrealizedPnlMicrodollars,
          .stopLossNanodollars = snapshot.activeStopLossNanodollars,
          .takeProfitNanodollars = snapshot.activeTakeProfitNanodollars,
          .protectionAmbiguityWarning = snapshot.protectionAmbiguityWarning,
          .isEnded = !snapshot.terminalReason.empty(),
          .terminalReason = snapshot.terminalReason,
          .currentBarIndex = snapshot.currentBarIndex,
          .lastOrderRejectedInsufficientCash =
              snapshot.lastOrderRejectedInsufficientCash,
          .hasNextBar = snapshot.hasNextBar,
          .fills = {}};
  account.fills.reserve(snapshot.newFills.size());
  for (const auto &fill : snapshot.newFills) {
    account.fills.push_back({.timestamp = fill.timestamp,
                             .isBuy = fill.side == engine::BacktestOrderSide::buy,
                             .quantityShares = fill.quantityShares,
                             .priceNanodollars = fill.priceNanodollars,
                             .amountMicrodollars = fill.amountMicrodollars});
  }
  return account;
}

} // namespace

struct ManualTradingSession::Impl final {
  std::unique_ptr<engine::ManualTradingExecution> execution;
};

ManualTradingSession::ManualTradingSession(std::unique_ptr<Impl> impl)
    : impl_{std::move(impl)} {}

ManualTradingSession::~ManualTradingSession() = default;

core::Result<std::unique_ptr<ManualTradingSession>> ManualTradingSession::start(
    std::vector<core::Bar> bars, const std::size_t startBarIndex,
    const std::int64_t initialCapitalMicrodollars) {
  auto execution = engine::ManualTradingExecution::start(
      std::move(bars), startBarIndex, initialCapitalMicrodollars);
  if (!execution.ok()) {
    return execution.error();
  }
  auto impl = std::make_unique<Impl>();
  impl->execution = std::move(execution).value();
  return std::make_unique<ManualTradingSession>(std::move(impl));
}

core::Result<void>
ManualTradingSession::buy(const std::int64_t quantityShares) {
  return impl_->execution->buy(quantityShares);
}

core::Result<void> ManualTradingSession::buyByCashPercent(
    const std::int32_t percentBasisPoints) {
  return impl_->execution->buyByCashPercent(percentBasisPoints);
}

core::Result<void> ManualTradingSession::cancelWorkingOrder() {
  return impl_->execution->cancelWorkingOrder();
}

core::Result<void> ManualTradingSession::closePosition() {
  return impl_->execution->closePosition();
}

core::Result<void> ManualTradingSession::setProtection(
    const std::optional<std::int64_t> stopLossNanodollars,
    const std::optional<std::int64_t> takeProfitNanodollars) {
  return impl_->execution->setProtection(stopLossNanodollars,
                                         takeProfitNanodollars);
}

core::Result<ManualTradingAccount> ManualTradingSession::advance() {
  auto advanced = impl_->execution->advance();
  if (!advanced.ok()) {
    return advanced.error();
  }
  return toAccount(advanced.value());
}

core::Result<ManualTradingAccount> ManualTradingSession::end() {
  auto ended = impl_->execution->end();
  if (!ended.ok()) {
    return ended.error();
  }
  return toAccount(ended.value());
}

ManualTradingAccount ManualTradingSession::snapshot() const {
  return toAccount(impl_->execution->snapshot());
}

core::Result<ManualTradingData>
loadManualTradingData(const std::filesystem::path &dataStore,
                      const std::string &snapshotId, const std::string &symbol,
                      const core::CancellationToken &cancellation) {
  if (symbol.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading symbol is empty");
  }
  auto reader =
      data::ReleaseSnapshotReader::open(dataStore, snapshotId, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  if (reader.value()->summary().timeframe != "ohlcv-1h") {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Manual Trading requires an hourly snapshot");
  }
  using namespace std::chrono;
  const auto rangeStart = core::Timestamp{sys_days{year{1} / January / 1}};
  const auto rangeEnd =
      core::Timestamp{sys_days{year{10000} / January / 1}};
  auto selection = reader.value()->select(
      {.symbols = {symbol},
       .range = {.start = rangeStart, .end = rangeEnd},
       .timeframe = "ohlcv-1h"},
      cancellation);
  if (!selection.ok()) {
    return selection.error();
  }
  if (selection.value().bars.empty()) {
    return core::makeError(core::ErrorCode::dataUnavailable,
                           "Manual Trading snapshot has no bars for the symbol");
  }
  ManualTradingData dataSnapshot{.bars = {},
                                 .identity = selection.value().identity};
  dataSnapshot.bars.reserve(selection.value().bars.size());
  for (const auto &bar : selection.value().bars) {
    dataSnapshot.bars.push_back(
        {.ts = bar.timestamp,
         .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
         .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
         .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
         .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
         .volume =
             static_cast<double>(bar.volumeMicroshares) / 1'000'000.0});
  }
  return dataSnapshot;
}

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

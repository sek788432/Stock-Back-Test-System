#include "Bte/Bindings/ManualTradingStart.h"

#include "Bte/Core/Digest.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Engine/Backtest.h"

#include <algorithm>
#include <chrono>
#include <compare>
#include <deque>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <string_view>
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

std::int64_t roundSignedUnits(const long double value) {
  constexpr auto minimum = std::numeric_limits<std::int64_t>::min();
  constexpr auto maximum = std::numeric_limits<std::int64_t>::max();
  if (value <= static_cast<long double>(minimum)) {
    return minimum;
  }
  if (value >= static_cast<long double>(maximum)) {
    return maximum;
  }
  const auto whole = static_cast<std::int64_t>(value);
  const auto fraction = value - static_cast<long double>(whole);
  if (fraction >= 0.5L) {
    return whole + 1;
  }
  if (fraction <= -0.5L) {
    return whole - 1;
  }
  return whole;
}

std::int64_t asNanodollars(const double price) {
  return roundSignedUnits(static_cast<long double>(price * 1'000'000'000.0));
}

ManualTradingAccount toAccount(const engine::ManualTradingSnapshot &snapshot) {
  const auto initial = snapshot.account.initialCapitalMicrodollars;
  const auto returnPpb =
      initial == 0
          ? std::int64_t{0}
          : roundSignedUnits(
                static_cast<long double>(snapshot.account.pnlMicrodollars) *
                1'000'000'000.0L / static_cast<long double>(initial));
  ManualTradingAccount account{
      .cashMicrodollars = snapshot.account.cashMicrodollars,
      .equityMicrodollars = snapshot.account.equityMicrodollars,
      .positionShares = snapshot.account.positionShares,
      .queuedQuantityShares = snapshot.queuedQuantityShares,
      .reservedCashMicrodollars = snapshot.reservedCashMicrodollars,
      .hasWorkingOrder = snapshot.hasWorkingOrder,
      .realizedPnlMicrodollars = snapshot.realizedPnlMicrodollars,
      .unrealizedPnlMicrodollars = snapshot.unrealizedPnlMicrodollars,
      .marketValueMicrodollars = snapshot.account.marketValueMicrodollars,
      .openBasisMicrodollars = snapshot.account.marketValueMicrodollars -
                               snapshot.unrealizedPnlMicrodollars,
      .markPriceNanodollars = snapshot.account.finalPriceNanodollars,
      .totalPnlMicrodollars = snapshot.account.pnlMicrodollars,
      .returnPartsPerBillion = returnPpb,
      .stopLossNanodollars = snapshot.activeStopLossNanodollars,
      .takeProfitNanodollars = snapshot.activeTakeProfitNanodollars,
      .protectionFilled = snapshot.protectionFilled,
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
    account.fills.push_back(
        {.timestamp = fill.timestamp,
         .isBuy = fill.side == engine::BacktestOrderSide::buy,
         .quantityShares = fill.quantityShares,
         .priceNanodollars = fill.priceNanodollars,
         .amountMicrodollars = fill.amountMicrodollars});
  }
  return account;
}

} // namespace

namespace {
struct FilledOrder;
} // namespace

struct ManualTradingSession::Impl final {
  void recordProtectionCancellations(
      const FilledOrder &filledOrder, std::size_t index,
      std::vector<results::ManualTradingRecord> &records);
  [[nodiscard]] core::Result<void>
  recordExecutionFill(const engine::ManualTradingSnapshot &before,
                      const engine::BacktestFill &fill, std::size_t index,
                      std::vector<results::ManualTradingRecord> &records);
  [[nodiscard]] core::Result<void>
  recordAdvance(const engine::ManualTradingSnapshot &before,
                const engine::ManualTradingSnapshot &after);
  std::unique_ptr<engine::ManualTradingExecution> execution;
  std::vector<core::Bar> bars;
  std::unique_ptr<results::ResultStore> resultStore;
  std::unique_ptr<results::ResultWriter> writer;
  std::uint64_t nextSequence = 0;
  std::uint64_t nextActionOrdinal = 0;
  std::uint64_t nextOrderOrdinal = 0;
  std::optional<std::string> workingOrderId;
  results::ManualTradingOrderRole workingOrderRole =
      results::ManualTradingOrderRole::entry;
  results::OrderSide workingOrderSide = results::OrderSide::buy;
  std::optional<std::string> stopOrderId;
  std::optional<std::string> targetOrderId;
  std::optional<std::string> ocoGroupId;
  bool draftFinalized = false;
  bool persistenceFailed = false;
  ManualTradingAccount acknowledgedAccount;
  results::RunStatus terminalStatus = results::RunStatus::running;
  std::string terminalReason;
  std::deque<std::vector<results::ManualTradingRecord>> pendingBatches;

  [[nodiscard]] std::string newOrderId() {
    return writer->resultId() + "-O" + std::to_string(++nextOrderOrdinal);
  }

  [[nodiscard]] results::ManualTradingRecord
  record(const core::Timestamp timestamp,
         results::ManualTradingRecordPayload payload) {
    return {.sequence = nextSequence++,
            .timestamp = timestamp,
            .payload = std::move(payload)};
  }

  [[nodiscard]] core::Result<void>
  append(std::vector<results::ManualTradingRecord> records) {
    if (!writer) {
      return {};
    }
    if (!records.empty()) {
      pendingBatches.push_back(std::move(records));
    }
    while (!pendingBatches.empty()) {
      const auto &batch = pendingBatches.front();
      const auto requestId = "batch-" + std::to_string(batch.front().sequence);
      auto written = writer->appendManualRecords(requestId, batch);
      if (!written.ok()) {
        persistenceFailed = true;
        return written.error();
      }
      pendingBatches.pop_front();
    }
    acknowledgedAccount = toAccount(execution->snapshot());
    return {};
  }

  [[nodiscard]] core::Result<void> finalizeDraft() {
    if (!writer || draftFinalized) {
      return {};
    }
    if (!pendingBatches.empty()) {
      auto flushed = append({});
      if (!flushed.ok()) {
        return flushed.error();
      }
    }
    if (terminalStatus == results::RunStatus::running) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Manual Trading session is still running");
    }
    const auto account = execution->snapshot().account;
    results::FinalSummary summary;
    if (terminalStatus == results::RunStatus::completed) {
      summary.finalEquityMicrodollars = account.equityMicrodollars;
      summary.pnlMicrodollars = account.pnlMicrodollars;
    }
    auto finalized =
        writer->finalizeDraft(terminalStatus, summary, terminalReason);
    if (!finalized.ok()) {
      return finalized.error();
    }
    draftFinalized = true;
    return {};
  }
};

ManualTradingSession::ManualTradingSession(std::unique_ptr<Impl> impl)
    : impl_{std::move(impl)} {}

ManualTradingSession::~ManualTradingSession() = default;

namespace {

results::ManualTradingPortfolioRecord
toPortfolioRecord(const engine::ManualTradingSnapshot &snapshot) {
  const auto account = toAccount(snapshot);
  return {.sourceBarIndex = snapshot.currentBarIndex,
          .cashMicrodollars = account.cashMicrodollars,
          .positionShares = account.positionShares,
          .openBasisMicrodollars = account.openBasisMicrodollars,
          .markPriceNanodollars = account.markPriceNanodollars,
          .marketValueMicrodollars = account.marketValueMicrodollars,
          .equityMicrodollars = account.equityMicrodollars,
          .realizedPnlMicrodollars = account.realizedPnlMicrodollars,
          .unrealizedPnlMicrodollars = account.unrealizedPnlMicrodollars,
          .totalPnlMicrodollars = account.totalPnlMicrodollars,
          .returnPartsPerBillion = account.returnPartsPerBillion};
}

results::ManualTradingActionRecord
actionRecord(const std::uint64_t ordinal, const std::size_t sourceBarIndex,
             const results::ManualTradingActionKind kind,
             const std::optional<std::string> &orderId = std::nullopt,
             const std::optional<results::OrderSide> side = std::nullopt,
             const std::optional<std::int64_t> quantity = std::nullopt,
             const std::optional<std::int32_t> percent = std::nullopt,
             const std::optional<std::int64_t> stop = std::nullopt,
             const std::optional<std::int64_t> target = std::nullopt) {
  return {.actionOrdinal = ordinal,
          .sourceBarIndex = sourceBarIndex,
          .effectiveBarIndex = sourceBarIndex + 1U,
          .kind = kind,
          .orderId = orderId,
          .side = side,
          .quantityShares = quantity,
          .percentBasisPoints = percent,
          .stopLossNanodollars = stop,
          .takeProfitNanodollars = target};
}

} // namespace

core::Result<std::unique_ptr<ManualTradingSession>>
ManualTradingSession::startRecorded(
    std::vector<core::Bar> bars, const std::size_t startBarIndex,
    const std::int64_t initialCapitalMicrodollars,
    const std::filesystem::path &resultStorePath,
    const std::filesystem::path &dataStorePath,
    const data::DataSelectionIdentity &identity, std::string symbol,
    const results::ManualTradingStartMode startMode) {
  if (bars.empty() || startBarIndex >= bars.size() || symbol.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Recorded Manual Trading start is invalid");
  }
  auto session = start(bars, startBarIndex, initialCapitalMicrodollars);
  if (!session.ok()) {
    return session.error();
  }
  auto resultStore = results::ResultStore::open(resultStorePath, dataStorePath);
  if (!resultStore.ok()) {
    return resultStore.error();
  }
  const auto end = bars.back().ts + std::chrono::hours{1};
  const results::RunDescriptor descriptor{
      .schemaVersion = 4,
      .universe = {symbol},
      .range = {.start = bars.front().ts, .end = end},
      .initialCapitalMicrodollars = initialCapitalMicrodollars,
      .strategyId = "manual-trading",
      .strategyHash = core::sha256("BTE-MANUAL-TRADING-ENGINE-V1"),
      .dataSelection = identity,
      .provenance = {},
      .manualTrading =
          results::ManualTradingDescriptor{
              .startMode = startMode,
              .resolvedStartBarIndex = startBarIndex,
              .resolvedStartTimestamp = bars[startBarIndex].ts,
              .initialCapitalMicrodollars = initialCapitalMicrodollars,
              .executionTimeframe = identity.timeframe,
              .pricePolicy = "retail-zero-fee-1bp-adverse",
              .numericPolicy = "fixed-point-v1",
          },
  };
  auto writer = resultStore.value()->begin(descriptor);
  if (!writer.ok()) {
    return writer.error();
  }
  auto impl = std::make_unique<Impl>();
  impl->execution = std::move(session.value()->impl_->execution);
  impl->bars = std::move(bars);
  impl->resultStore = std::move(resultStore).value();
  impl->writer = std::move(writer).value();
  const auto initial = impl->execution->snapshot();
  std::vector<results::ManualTradingRecord> records;
  records.push_back(
      impl->record(impl->bars[startBarIndex].ts, toPortfolioRecord(initial)));
  auto persisted = impl->append(std::move(records));
  if (!persisted.ok()) {
    return persisted.error();
  }
  return std::make_unique<ManualTradingSession>(std::move(impl));
}

core::Result<std::unique_ptr<ManualTradingSession>>
ManualTradingSession::start(std::vector<core::Bar> bars,
                            const std::size_t startBarIndex,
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
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->buy(quantityShares);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::ManualTradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::ManualTradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::ManualTradingActionKind::buyShares, orderId,
                   results::OrderSide::buy, snapshot.queuedQuantityShares)));
  records.push_back(impl_->record(
      timestamp, results::ManualTradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = results::ManualTradingOrderRole::entry,
                     .side = results::OrderSide::buy,
                     .type = results::ManualTradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::ManualTradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void>
ManualTradingSession::buyByCashPercent(const std::int32_t percentBasisPoints) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->buyByCashPercent(percentBasisPoints);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::ManualTradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::ManualTradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::ManualTradingActionKind::buyCashPercent, orderId,
                   results::OrderSide::buy, snapshot.queuedQuantityShares,
                   percentBasisPoints)));
  records.push_back(impl_->record(
      timestamp, results::ManualTradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = impl_->workingOrderRole,
                     .side = impl_->workingOrderSide,
                     .type = results::ManualTradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::ManualTradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> ManualTradingSession::cancelWorkingOrder() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto canceled = impl_->execution->cancelWorkingOrder();
  if (!canceled.ok() || !impl_->writer) {
    return canceled;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  const auto orderId = impl_->workingOrderId.value_or("unknown");
  const auto orderRole = impl_->workingOrderRole;
  const auto orderSide = impl_->workingOrderSide;
  impl_->workingOrderId.reset();
  impl_->workingOrderRole = results::ManualTradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  std::vector<results::ManualTradingRecord> records;
  records.push_back(impl_->record(
      timestamp, actionRecord(impl_->nextActionOrdinal++, index,
                              results::ManualTradingActionKind::cancelOrder,
                              orderId, results::OrderSide::none)));
  records.push_back(impl_->record(
      timestamp, results::ManualTradingOrderRecord{
                     .orderId = orderId,
                     .revision = 2,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = orderRole,
                     .side = orderSide,
                     .type = results::ManualTradingOrderType::market,
                     .quantityShares = std::nullopt,
                     .activationBarIndex = index + 1U,
                     .status = results::ManualTradingOrderStatus::canceled,
                     .reason = "UserCanceled",
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> ManualTradingSession::closePosition() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->closePosition();
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::ManualTradingOrderRole::discretionaryExit;
  impl_->workingOrderSide = results::OrderSide::sell;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::ManualTradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::ManualTradingActionKind::closePosition, orderId,
                   results::OrderSide::sell, snapshot.queuedQuantityShares)));
  records.push_back(impl_->record(
      timestamp, results::ManualTradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = results::ManualTradingOrderRole::discretionaryExit,
                     .side = results::OrderSide::sell,
                     .type = results::ManualTradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::ManualTradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> ManualTradingSession::setProtection(
    const std::optional<std::int64_t> stopLossNanodollars,
    const std::optional<std::int64_t> takeProfitNanodollars) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->setProtection(stopLossNanodollars,
                                                  takeProfitNanodollars);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  const bool removing =
      !stopLossNanodollars.has_value() && !takeProfitNanodollars.has_value();
  const auto oldStop = impl_->stopOrderId;
  const auto oldTarget = impl_->targetOrderId;
  impl_->stopOrderId.reset();
  impl_->targetOrderId.reset();
  impl_->ocoGroupId.reset();
  std::vector<results::ManualTradingRecord> records;
  const auto actionKind =
      removing ? results::ManualTradingActionKind::removeProtection
               : results::ManualTradingActionKind::setProtection;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index, actionKind, std::nullopt,
                   results::OrderSide::none, std::nullopt, std::nullopt,
                   stopLossNanodollars, takeProfitNanodollars)));
  for (const auto &[orderId, role] :
       {std::pair{oldStop, results::ManualTradingOrderRole::stopLoss},
        std::pair{oldTarget, results::ManualTradingOrderRole::takeProfit}}) {
    if (orderId.has_value()) {
      records.push_back(impl_->record(
          timestamp,
          results::ManualTradingOrderRecord{
              .orderId = *orderId,
              .revision = 2,
              .ocoGroupId = std::nullopt,
              .replacesOrderId = std::nullopt,
              .role = role,
              .side = results::OrderSide::sell,
              .type = role == results::ManualTradingOrderRole::stopLoss
                          ? results::ManualTradingOrderType::stop
                          : results::ManualTradingOrderType::limit,
              .quantityShares = std::nullopt,
              .activationBarIndex = index + 1U,
              .status = results::ManualTradingOrderStatus::canceled,
              .reason = "ProtectionReplacedOrRemoved",
          }));
    }
  }
  if (!removing) {
    const auto group = impl_->writer->resultId() + "-G" +
                       std::to_string(impl_->nextActionOrdinal);
    impl_->ocoGroupId = group;
    if (stopLossNanodollars.has_value()) {
      const auto orderId = impl_->newOrderId();
      impl_->stopOrderId = orderId;
      records.push_back(impl_->record(
          timestamp, results::ManualTradingOrderRecord{
                         .orderId = orderId,
                         .revision = 1,
                         .ocoGroupId = group,
                         .replacesOrderId = oldStop,
                         .role = results::ManualTradingOrderRole::stopLoss,
                         .side = results::OrderSide::sell,
                         .type = results::ManualTradingOrderType::stop,
                         .quantityShares = snapshot.account.positionShares,
                         .activationBarIndex = index + 1U,
                         .status = results::ManualTradingOrderStatus::working,
                         .reason = std::nullopt,
                     }));
    }
    if (takeProfitNanodollars.has_value()) {
      const auto orderId = impl_->newOrderId();
      impl_->targetOrderId = orderId;
      records.push_back(impl_->record(
          timestamp, results::ManualTradingOrderRecord{
                         .orderId = orderId,
                         .revision = 1,
                         .ocoGroupId = group,
                         .replacesOrderId = oldTarget,
                         .role = results::ManualTradingOrderRole::takeProfit,
                         .side = results::OrderSide::sell,
                         .type = results::ManualTradingOrderType::limit,
                         .quantityShares = snapshot.account.positionShares,
                         .activationBarIndex = index + 1U,
                         .status = results::ManualTradingOrderStatus::working,
                         .reason = std::nullopt,
                     }));
    }
  }
  return impl_->append(std::move(records));
}

namespace {
constexpr results::ManualTradingOrderType
orderTypeForRole(const results::ManualTradingOrderRole role) {
  using Role = results::ManualTradingOrderRole;
  switch (role) {
  case Role::stopLoss:
    return results::ManualTradingOrderType::stop;
  case Role::takeProfit:
    return results::ManualTradingOrderType::limit;
  default:
    return results::ManualTradingOrderType::market;
  }
}

struct FilledOrder final {
  std::string orderId;
  results::ManualTradingOrderRole role = results::ManualTradingOrderRole::entry;
};
} // namespace

void ManualTradingSession::Impl::recordProtectionCancellations(
    const FilledOrder &filledOrder, const std::size_t index,
    std::vector<results::ManualTradingRecord> &records) {
  const auto &bar = bars[index];
  const auto pending = workingOrderId;
  if (pending.has_value() && *pending != filledOrder.orderId) {
    records.push_back(record(
        bar.ts, results::ManualTradingOrderRecord{
                    .orderId = *pending,
                    .revision = 2,
                    .ocoGroupId = std::nullopt,
                    .replacesOrderId = std::nullopt,
                    .role = workingOrderRole,
                    .side = workingOrderSide,
                    .type = results::ManualTradingOrderType::market,
                    .quantityShares = std::nullopt,
                    .activationBarIndex = index,
                    .status = results::ManualTradingOrderStatus::canceled,
                    .reason = "ProtectiveExitTookPriority",
                }));
  }
  {
    const auto sibling =
        filledOrder.role == results::ManualTradingOrderRole::stopLoss
            ? targetOrderId
            : stopOrderId;
    if (sibling.has_value()) {
      records.push_back(record(
          bar.ts, results::ManualTradingOrderRecord{
                      .orderId = *sibling,
                      .revision = 2,
                      .ocoGroupId = std::nullopt,
                      .replacesOrderId = std::nullopt,
                      .role = filledOrder.role ==
                                      results::ManualTradingOrderRole::stopLoss
                                  ? results::ManualTradingOrderRole::takeProfit
                                  : results::ManualTradingOrderRole::stopLoss,
                      .side = results::OrderSide::sell,
                      .type = filledOrder.role ==
                                      results::ManualTradingOrderRole::stopLoss
                                  ? results::ManualTradingOrderType::limit
                                  : results::ManualTradingOrderType::stop,
                      .quantityShares = std::nullopt,
                      .activationBarIndex = index,
                      .status = results::ManualTradingOrderStatus::canceled,
                      .reason = "OcoSiblingFilled",
                  }));
    }
  }
}

core::Result<void> ManualTradingSession::Impl::recordExecutionFill(
    const engine::ManualTradingSnapshot &before,
    const engine::BacktestFill &fill, const std::size_t index,
    std::vector<results::ManualTradingRecord> &records) {
  const auto &bar = bars[index];
  const auto stopLevel = before.activeStopLossNanodollars.value_or(0);
  const auto targetLevel = before.activeTakeProfitNanodollars.value_or(0);
  auto orderId = workingOrderId;
  const bool isBuy = fill.side == engine::BacktestOrderSide::buy;
  auto orderRole = isBuy ? results::ManualTradingOrderRole::entry
                         : results::ManualTradingOrderRole::discretionaryExit;
  auto fillReason = results::ManualTradingFillReason::nextBarOpen;
  bool protectiveExit = false;
  const auto stopTouched =
      (stopLevel > 0) && (asNanodollars(bar.open) <= stopLevel ||
                          asNanodollars(bar.low) <= stopLevel);
  const auto targetTouched =
      (targetLevel > 0) && (asNanodollars(bar.open) >= targetLevel ||
                            asNanodollars(bar.high) >= targetLevel);
  if (!isBuy && before.account.positionShares > 0 &&
      (stopTouched || targetTouched)) {
    protectiveExit = true;
    if (stopTouched) {
      orderId = stopOrderId;
      orderRole = results::ManualTradingOrderRole::stopLoss;
      fillReason = asNanodollars(bar.open) <= stopLevel
                       ? results::ManualTradingFillReason::stopOpenGap
                       : results::ManualTradingFillReason::stopTouch;
    } else {
      orderId = targetOrderId;
      orderRole = results::ManualTradingOrderRole::takeProfit;
      fillReason = asNanodollars(bar.open) >= targetLevel
                       ? results::ManualTradingFillReason::targetOpenGap
                       : results::ManualTradingFillReason::targetTouch;
    }
  }
  if (!orderId.has_value()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Manual Trading fill has no matching order");
  }
  const auto orderSide =
      isBuy ? results::OrderSide::buy : results::OrderSide::sell;
  records.push_back(
      record(bar.ts, results::ManualTradingOrderRecord{
                         .orderId = *orderId,
                         .revision = 2,
                         .ocoGroupId = std::nullopt,
                         .replacesOrderId = std::nullopt,
                         .role = orderRole,
                         .side = orderSide,
                         .type = orderTypeForRole(orderRole),
                         .quantityShares = fill.quantityShares,
                         .activationBarIndex = index,
                         .status = results::ManualTradingOrderStatus::filled,
                         .reason = std::nullopt,
                     }));
  const auto openNanodollars = asNanodollars(bar.open);
  const auto adverseNanodollars = isBuy
                                      ? fill.priceNanodollars - openNanodollars
                                      : openNanodollars - fill.priceNanodollars;
  const auto slippage = static_cast<std::int64_t>(std::max(
      0.0L, static_cast<long double>(adverseNanodollars) *
                static_cast<long double>(fill.quantityShares) / 1'000.0L));
  records.push_back(record(
      bar.ts, results::ManualTradingFillRecord{
                  .fillId = writer->resultId() + "-F" + std::to_string(index),
                  .orderId = *orderId,
                  .sourceBarIndex = index,
                  .side = orderSide,
                  .quantityShares = fill.quantityShares,
                  .priceNanodollars = fill.priceNanodollars,
                  .notionalMicrodollars = fill.amountMicrodollars,
                  .feeMicrodollars = 0,
                  .slippageMicrodollars = slippage,
                  .reason = fillReason,
              }));

  if (protectiveExit) {
    recordProtectionCancellations({.orderId = *orderId, .role = orderRole},
                                  index, records);
  }
  workingOrderId.reset();
  workingOrderRole = results::ManualTradingOrderRole::entry;
  workingOrderSide = results::OrderSide::buy;
  stopOrderId.reset();
  targetOrderId.reset();
  ocoGroupId.reset();

  return {};
}

core::Result<void> ManualTradingSession::Impl::recordAdvance(
    const engine::ManualTradingSnapshot &before,
    const engine::ManualTradingSnapshot &after) {
  const auto index = after.currentBarIndex;
  const auto &bar = bars[index];
  std::vector<results::ManualTradingRecord> records;
  if (!after.newFills.empty()) {
    const auto recorded =
        recordExecutionFill(before, after.newFills.front(), index, records);
    if (!recorded.ok()) {
      return recorded.error();
    }
  } else if (const auto pending = workingOrderId;
             after.lastOrderRejectedInsufficientCash && pending.has_value()) {
    records.push_back(record(
        bar.ts, results::ManualTradingOrderRecord{
                    .orderId = *pending,
                    .revision = 2,
                    .ocoGroupId = std::nullopt,
                    .replacesOrderId = std::nullopt,
                    .role = results::ManualTradingOrderRole::entry,
                    .side = results::OrderSide::buy,
                    .type = results::ManualTradingOrderType::market,
                    .quantityShares = std::nullopt,
                    .activationBarIndex = index,
                    .status = results::ManualTradingOrderStatus::rejected,
                    .reason = "InsufficientCashAtExecution",
                }));
    workingOrderId.reset();
  } else {
    workingOrderId.reset();
  }
  if (after.protectionAmbiguityWarning) {
    records.push_back(record(
        bar.ts,
        results::ManualTradingWarningRecord{
            .sourceBarIndex = index,
            .code = "ambiguous-protection",
            .text = "Stop and target were both touched; the stop executed"}));
  }
  records.push_back(record(bar.ts, toPortfolioRecord(after)));
  if (!after.hasNextBar) {
    terminalStatus = results::RunStatus::completed;
    terminalReason = "DataExhausted";
    records.push_back(record(
        bar.ts,
        results::ManualTradingTerminalRecord{
            .reason = results::ManualTradingTerminalReason::dataExhausted,
            .finalBarIndex = index}));
  }
  auto persisted = append(std::move(records));
  if (!persisted.ok()) {
    return persisted.error();
  }
  if (!after.hasNextBar) {
    auto finalized = finalizeDraft();
    if (!finalized.ok()) {
      return finalized.error();
    }
  }
  return {};
}

core::Result<ManualTradingAccount> ManualTradingSession::advance() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  const auto before = impl_->execution->snapshot();
  auto advanced = impl_->execution->advance();
  if (!advanced.ok()) {
    return advanced.error();
  }
  if (impl_->writer) {
    const auto recorded = impl_->recordAdvance(before, advanced.value());
    if (!recorded.ok()) {
      return recorded.error();
    }
  }
  return toAccount(advanced.value());
}

core::Result<ManualTradingAccount> ManualTradingSession::end() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Manual Trading recording failed; execution is paused");
  }
  auto ended = impl_->execution->end();
  if (!ended.ok()) {
    return ended.error();
  }
  if (impl_->writer) {
    const auto index = ended.value().currentBarIndex;
    const auto timestamp = impl_->bars[index].ts;
    std::vector<results::ManualTradingRecord> records;
    auto endAction = actionRecord(impl_->nextActionOrdinal++, index,
                                  results::ManualTradingActionKind::endSession);
    endAction.effectiveBarIndex = index;
    records.push_back(impl_->record(timestamp, std::move(endAction)));
    if (const auto pending = impl_->workingOrderId; pending.has_value()) {
      records.push_back(impl_->record(
          timestamp, results::ManualTradingOrderRecord{
                         .orderId = *pending,
                         .revision = 2,
                         .ocoGroupId = std::nullopt,
                         .replacesOrderId = std::nullopt,
                         .role = impl_->workingOrderRole,
                         .side = impl_->workingOrderSide,
                         .type = results::ManualTradingOrderType::market,
                         .quantityShares = std::nullopt,
                         .activationBarIndex = index + 1U,
                         .status = results::ManualTradingOrderStatus::canceled,
                         .reason = "EndOfRun",
                     }));
    }
    for (const auto &[orderId, role] :
         {std::pair{impl_->stopOrderId,
                    results::ManualTradingOrderRole::stopLoss},
          std::pair{impl_->targetOrderId,
                    results::ManualTradingOrderRole::takeProfit}}) {
      if (orderId.has_value()) {
        records.push_back(impl_->record(
            timestamp,
            results::ManualTradingOrderRecord{
                .orderId = *orderId,
                .revision = 2,
                .ocoGroupId = std::nullopt,
                .replacesOrderId = std::nullopt,
                .role = role,
                .side = results::OrderSide::sell,
                .type = role == results::ManualTradingOrderRole::stopLoss
                            ? results::ManualTradingOrderType::stop
                            : results::ManualTradingOrderType::limit,
                .quantityShares = std::nullopt,
                .activationBarIndex = index + 1U,
                .status = results::ManualTradingOrderStatus::canceled,
                .reason = "EndOfRun",
            }));
      }
    }
    impl_->workingOrderId.reset();
    impl_->stopOrderId.reset();
    impl_->targetOrderId.reset();
    impl_->ocoGroupId.reset();
    records.push_back(
        impl_->record(timestamp, toPortfolioRecord(ended.value())));
    records.push_back(impl_->record(
        timestamp,
        results::ManualTradingTerminalRecord{
            .reason = results::ManualTradingTerminalReason::userEnded,
            .finalBarIndex = index}));
    impl_->terminalStatus = results::RunStatus::completed;
    impl_->terminalReason = "UserEnded";
    auto persisted = impl_->append(std::move(records));
    if (!persisted.ok()) {
      return persisted.error();
    }
    auto finalized = impl_->finalizeDraft();
    if (!finalized.ok()) {
      return finalized.error();
    }
  }
  return toAccount(ended.value());
}

core::Result<results::FinalizedResult> ManualTradingSession::save() {
  if (!impl_->writer || !impl_->resultStore) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading session is not recorded");
  }
  auto finalized = impl_->finalizeDraft();
  if (!finalized.ok()) {
    return finalized.error();
  }
  return impl_->resultStore->publishDraft(impl_->writer->resultId());
}

core::Result<void> ManualTradingSession::discard() {
  if (!impl_->writer || !impl_->resultStore || !impl_->draftFinalized) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading session has no finished draft");
  }
  return impl_->resultStore->discardDraft(impl_->writer->resultId());
}

const std::string &ManualTradingSession::resultId() const noexcept {
  static const std::string empty;
  return impl_->writer ? impl_->writer->resultId() : empty;
}

ManualTradingAccount ManualTradingSession::snapshot() const {
  return impl_->writer ? impl_->acknowledgedAccount
                       : toAccount(impl_->execution->snapshot());
}

bool ManualTradingSession::persistenceFailed() const noexcept {
  return impl_->persistenceFailed;
}

core::Result<ManualTradingData>
loadManualTradingData(const ManualTradingDataRequest &request,
                      const core::CancellationToken &cancellation) {
  if (request.symbol.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading symbol is empty");
  }
  auto reader = data::ReleaseSnapshotReader::open(
      request.dataStore, request.snapshotId, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  if (reader.value()->summary().timeframe != "ohlcv-1h") {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Manual Trading requires an hourly snapshot");
  }
  using namespace std::chrono;
  const auto rangeStart = core::Timestamp{sys_days{year{1} / January / 1}};
  const auto rangeEnd = core::Timestamp{sys_days{year{10000} / January / 1}};
  auto selection =
      reader.value()->select({.symbols = {request.symbol},
                              .range = {.start = rangeStart, .end = rangeEnd},
                              .timeframe = "ohlcv-1h"},
                             cancellation);
  if (!selection.ok()) {
    return selection.error();
  }
  if (selection.value().bars.empty()) {
    return core::makeError(
        core::ErrorCode::dataUnavailable,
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
         .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0});
  }
  return dataSnapshot;
}

core::Result<std::vector<ManualTradingSavedSession>>
listManualTradingSessions(const std::filesystem::path &resultStorePath,
                          const std::filesystem::path &dataStorePath,
                          const core::CancellationToken &cancellation) {
  auto store =
      results::ResultStore::open(resultStorePath, dataStorePath, cancellation);
  if (!store.ok()) {
    return store.error();
  }
  auto saved = store.value()->list(cancellation);
  if (!saved.ok()) {
    return saved.error();
  }
  auto drafts = store.value()->listDrafts(cancellation);
  if (!drafts.ok()) {
    return drafts.error();
  }
  std::vector<ManualTradingSavedSession> sessions;
  const auto addManual = [&sessions](const auto &summaries,
                                     const bool isDraft) {
    for (const auto &summary : summaries) {
      if (summary.strategyId == "manual-trading") {
        auto protectedSummary = summary;
        protectedSummary.displayName.clear();
        protectedSummary.runRangeStartUtcMillis = 0;
        protectedSummary.runRangeEndUtcMillis = 0;
        sessions.push_back(
            {.summary = std::move(protectedSummary), .isDraft = isDraft});
      }
    }
  };
  addManual(saved.value(), false);
  addManual(drafts.value(), true);
  std::ranges::sort(sessions, [](const auto &left, const auto &right) {
    if (left.summary.savedUtcMillis != right.summary.savedUtcMillis) {
      return left.summary.savedUtcMillis > right.summary.savedUtcMillis;
    }
    return left.summary.resultId < right.summary.resultId;
  });
  return sessions;
}

core::Result<ManualTradingSessionReview>
openManualTradingSession(const std::filesystem::path &resultStorePath,
                         const std::filesystem::path &dataStorePath,
                         const std::string &resultId,
                         const core::CancellationToken &cancellation) {
  auto store =
      results::ResultStore::open(resultStorePath, dataStorePath, cancellation);
  if (!store.ok()) {
    return store.error();
  }
  auto opened = store.value()->openResultWithData(resultId, cancellation);
  bool isDraft = false;
  if (!opened.ok() && opened.error().code == core::ErrorCode::notFound) {
    opened = store.value()->openDraftWithData(resultId, cancellation);
    isDraft = opened.ok();
  }
  if (!opened.ok()) {
    return opened.error();
  }
  if (!opened.value().result.manualTrading.has_value() ||
      opened.value().result.schemaVersion != 4) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result is not a Manual Trading session");
  }
  return ManualTradingSessionReview{.opened = std::move(opened).value(),
                                    .isDraft = isDraft};
}

core::Result<results::FinalizedResult>
publishManualTradingDraft(const std::filesystem::path &resultStorePath,
                          const std::filesystem::path &dataStorePath,
                          const std::string &resultId) {
  auto store = results::ResultStore::open(resultStorePath, dataStorePath);
  if (!store.ok()) {
    return store.error();
  }
  return store.value()->publishDraft(resultId);
}

core::Result<void>
discardManualTradingDraft(const std::filesystem::path &resultStorePath,
                          const std::filesystem::path &dataStorePath,
                          const std::string &resultId) {
  auto store = results::ResultStore::open(resultStorePath, dataStorePath);
  if (!store.ok()) {
    return store.error();
  }
  return store.value()->discardDraft(resultId);
}

core::Result<ManualTradingStart>
resolveManualTradingDate(const std::span<const core::Bar> bars,
                         const core::Timestamp requestedUtcDate) {
  if (std::chrono::floor<std::chrono::days>(requestedUtcDate) !=
      requestedUtcDate) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Requested Manual Trading date must be UTC midnight");
  }
  auto days = eligibleDays(bars);
  if (!days.ok()) {
    return days.error();
  }
  const auto matching =
      std::find_if(days.value().begin(), days.value().end(),
                   [requestedUtcDate](const EligibleDay &day) {
                     return day.date >= requestedUtcDate;
                   });
  if (matching == days.value().end()) {
    return core::makeError(
        core::ErrorCode::dataUnavailable,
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
  std::uniform_int_distribution<std::size_t> choose{0U,
                                                    days.value().size() - 1U};
  return toStart(days.value()[choose(generator)]);
}

} // namespace bte::bindings

#include "Bte/Bindings/TradingStart.h"

#include "Bte/Core/Digest.h"
#include "Bte/Data/ReleaseSnapshot.h"
#include "Bte/Engine/Backtest.h"

#include <algorithm>
#include <chrono>
#include <compare>
#include <deque>
#include <filesystem>
#include <functional> // IWYU pragma: keep
#include <initializer_list>
#include <limits>
#include <map> // IWYU pragma: keep
#include <random>
#include <string>
#include <string_view> // IWYU pragma: keep
#include <tuple>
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
  return days;
}

TradingStart toStart(const EligibleDay &day) {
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

TradingAccount toAccount(const engine::TradingSnapshot &snapshot) {
  const auto initial = snapshot.account.initialCapitalMicrodollars;
  const auto returnPpb =
      initial == 0
          ? std::int64_t{0}
          : roundSignedUnits(
                static_cast<long double>(snapshot.account.pnlMicrodollars) *
                1'000'000'000.0L / static_cast<long double>(initial));
  TradingAccount account{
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
      .protectionFilled = snapshot.protectiveFillReason.has_value(),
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

struct TradingSession::Impl final {
  void
  recordProtectionCancellations(const FilledOrder &filledOrder,
                                std::size_t index,
                                std::vector<results::TradingRecord> &records);
  [[nodiscard]] core::Result<void>
  recordExecutionFill(results::TradingFillReason fillReason,
                      const engine::BacktestFill &fill, std::size_t index,
                      std::vector<results::TradingRecord> &records);
  [[nodiscard]] core::Result<void>
  recordAdvance(const engine::TradingSnapshot &after);
  std::unique_ptr<engine::TradingExecution> execution;
  std::vector<core::Bar> bars;
  std::unique_ptr<results::ResultStore> resultStore;
  std::unique_ptr<results::ResultWriter> writer;
  std::uint64_t nextSequence = 0;
  std::uint64_t nextActionOrdinal = 0;
  std::uint64_t nextOrderOrdinal = 0;
  std::optional<std::string> workingOrderId;
  results::TradingOrderRole workingOrderRole = results::TradingOrderRole::entry;
  results::OrderSide workingOrderSide = results::OrderSide::buy;
  std::optional<std::string> stopOrderId;
  std::optional<std::string> targetOrderId;
  std::optional<std::string> ocoGroupId;
  bool draftFinalized = false;
  bool persistenceFailed = false;
  TradingAccount acknowledgedAccount;
  results::RunStatus terminalStatus = results::RunStatus::running;
  std::string terminalReason;
  std::deque<std::vector<results::TradingRecord>> pendingBatches;

  [[nodiscard]] std::string newOrderId() {
    return writer->resultId() + "-O" + std::to_string(++nextOrderOrdinal);
  }

  [[nodiscard]] results::TradingRecord
  record(const core::Timestamp timestamp,
         results::TradingRecordPayload payload) {
    return {.sequence = nextSequence++,
            .timestamp = timestamp,
            .payload = std::move(payload)};
  }

  [[nodiscard]] core::Result<void>
  append(std::vector<results::TradingRecord> records) {
    if (!records.empty()) {
      pendingBatches.push_back(std::move(records));
    }
    while (!pendingBatches.empty()) {
      const auto &batch = pendingBatches.front();
      const auto requestId = "batch-" + std::to_string(batch.front().sequence);
      auto written = writer->appendTradingRecords(requestId, batch);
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
                             "Simulated Trading session is still running");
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

TradingSession::TradingSession(std::unique_ptr<Impl> impl)
    : impl_{std::move(impl)} {}

TradingSession::~TradingSession() = default;

namespace {

results::TradingPortfolioRecord
toPortfolioRecord(const engine::TradingSnapshot &snapshot) {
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

results::TradingActionRecord
actionRecord(const std::uint64_t ordinal, const std::size_t sourceBarIndex,
             const results::TradingActionKind kind,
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

core::Result<std::unique_ptr<TradingSession>> TradingSession::startRecorded(
    std::vector<core::Bar> bars, const std::size_t startBarIndex,
    const std::int64_t initialCapitalMicrodollars,
    const std::filesystem::path &resultStorePath,
    const std::filesystem::path &dataStorePath,
    const data::DataSelectionIdentity &identity, std::string symbol,
    const results::TradingStartMode startMode) {
  if (bars.empty() || startBarIndex >= bars.size() || symbol.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Recorded Simulated Trading start is invalid");
  }
  if (identity.profile ==
      data::snapshotProfileName(data::SnapshotProfile::yahooRegularSession)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading does not support "
                           "yahooRegularSession research snapshots");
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
      .strategyHash = core::sha256("BTE-MANUAL-TRADING-ENGINE-V2"),
      .dataSelection = identity,
      .provenance = {},
      .trading =
          results::TradingDescriptor{
              .modeVersion = 2,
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
  std::vector<results::TradingRecord> records;
  records.push_back(
      impl->record(impl->bars[startBarIndex].ts, toPortfolioRecord(initial)));
  auto persisted = impl->append(std::move(records));
  if (!persisted.ok()) {
    return persisted.error();
  }
  return std::make_unique<TradingSession>(std::move(impl));
}

core::Result<std::unique_ptr<TradingSession>>
TradingSession::start(std::vector<core::Bar> bars,
                      const std::size_t startBarIndex,
                      const std::int64_t initialCapitalMicrodollars) {
  auto execution = engine::TradingExecution::start(
      std::move(bars), startBarIndex, initialCapitalMicrodollars);
  if (!execution.ok()) {
    return execution.error();
  }
  auto impl = std::make_unique<Impl>();
  impl->execution = std::move(execution).value();
  return std::make_unique<TradingSession>(std::move(impl));
}

core::Result<void> TradingSession::buy(const std::int64_t quantityShares) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->buy(quantityShares);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::TradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::TradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::TradingActionKind::buyShares, orderId,
                   results::OrderSide::buy, snapshot.queuedQuantityShares)));
  records.push_back(impl_->record(
      timestamp, results::TradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = results::TradingOrderRole::entry,
                     .side = results::OrderSide::buy,
                     .type = results::TradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::TradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void>
TradingSession::sellShort(const std::int64_t quantityShares) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->sellShort(quantityShares);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  return recordShortOrder(std::nullopt);
}

core::Result<void>
TradingSession::sellShortByCashPercent(const std::int32_t percentBasisPoints) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->sellShortByCashPercent(percentBasisPoints);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  return recordShortOrder(percentBasisPoints);
}

core::Result<void> TradingSession::recordShortOrder(
    const std::optional<std::int32_t> percentBasisPoints) {
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::TradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::sell;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::TradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   percentBasisPoints.has_value()
                       ? results::TradingActionKind::sellShortCashPercent
                       : results::TradingActionKind::sellShortShares,
                   orderId, results::OrderSide::sell,
                   snapshot.queuedQuantityShares, percentBasisPoints)));
  records.push_back(impl_->record(
      timestamp, results::TradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = results::TradingOrderRole::entry,
                     .side = results::OrderSide::sell,
                     .type = results::TradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::TradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void>
TradingSession::buyByCashPercent(const std::int32_t percentBasisPoints) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->buyByCashPercent(percentBasisPoints);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::TradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::TradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::TradingActionKind::buyCashPercent, orderId,
                   results::OrderSide::buy, snapshot.queuedQuantityShares,
                   percentBasisPoints)));
  records.push_back(impl_->record(
      timestamp, results::TradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = impl_->workingOrderRole,
                     .side = impl_->workingOrderSide,
                     .type = results::TradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::TradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> TradingSession::cancelWorkingOrder() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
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
  impl_->workingOrderRole = results::TradingOrderRole::entry;
  impl_->workingOrderSide = results::OrderSide::buy;
  std::vector<results::TradingRecord> records;
  records.push_back(impl_->record(
      timestamp, actionRecord(impl_->nextActionOrdinal++, index,
                              results::TradingActionKind::cancelOrder, orderId,
                              results::OrderSide::none)));
  records.push_back(impl_->record(
      timestamp, results::TradingOrderRecord{
                     .orderId = orderId,
                     .revision = 2,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = orderRole,
                     .side = orderSide,
                     .type = results::TradingOrderType::market,
                     .quantityShares = std::nullopt,
                     .activationBarIndex = index + 1U,
                     .status = results::TradingOrderStatus::canceled,
                     .reason = "UserCanceled",
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> TradingSession::closePosition() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->closePosition();
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto orderId = impl_->newOrderId();
  impl_->workingOrderId = orderId;
  impl_->workingOrderRole = results::TradingOrderRole::discretionaryExit;
  impl_->workingOrderSide = snapshot.account.positionShares > 0
                                ? results::OrderSide::sell
                                : results::OrderSide::buy;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  std::vector<results::TradingRecord> records;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index,
                   results::TradingActionKind::closePosition, orderId,
                   impl_->workingOrderSide, snapshot.queuedQuantityShares)));
  records.push_back(impl_->record(
      timestamp, results::TradingOrderRecord{
                     .orderId = orderId,
                     .revision = 1,
                     .ocoGroupId = std::nullopt,
                     .replacesOrderId = std::nullopt,
                     .role = results::TradingOrderRole::discretionaryExit,
                     .side = impl_->workingOrderSide,
                     .type = results::TradingOrderType::market,
                     .quantityShares = snapshot.queuedQuantityShares,
                     .activationBarIndex = index + 1U,
                     .status = results::TradingOrderStatus::working,
                     .reason = std::nullopt,
                 }));
  return impl_->append(std::move(records));
}

core::Result<void> TradingSession::setProtection(
    const std::optional<std::int64_t> stopLossNanodollars,
    const std::optional<std::int64_t> takeProfitNanodollars) {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto accepted = impl_->execution->setProtection(stopLossNanodollars,
                                                  takeProfitNanodollars);
  if (!accepted.ok() || !impl_->writer) {
    return accepted;
  }
  const auto snapshot = impl_->execution->snapshot();
  const auto protectionSide = snapshot.account.positionShares > 0
                                  ? results::OrderSide::sell
                                  : results::OrderSide::buy;
  const auto protectionQuantity = snapshot.account.positionShares > 0
                                      ? snapshot.account.positionShares
                                      : -snapshot.account.positionShares;
  const auto index = snapshot.currentBarIndex;
  const auto timestamp = impl_->bars[index].ts;
  const bool removing =
      !stopLossNanodollars.has_value() && !takeProfitNanodollars.has_value();
  const auto oldStop = impl_->stopOrderId;
  const auto oldTarget = impl_->targetOrderId;
  impl_->stopOrderId.reset();
  impl_->targetOrderId.reset();
  impl_->ocoGroupId.reset();
  std::vector<results::TradingRecord> records;
  const auto actionKind = removing
                              ? results::TradingActionKind::removeProtection
                              : results::TradingActionKind::setProtection;
  records.push_back(impl_->record(
      timestamp,
      actionRecord(impl_->nextActionOrdinal++, index, actionKind, std::nullopt,
                   results::OrderSide::none, std::nullopt, std::nullopt,
                   stopLossNanodollars, takeProfitNanodollars)));
  for (const auto &[orderId, role] :
       {std::pair{oldStop, results::TradingOrderRole::stopLoss},
        std::pair{oldTarget, results::TradingOrderRole::takeProfit}}) {
    if (orderId.has_value()) {
      records.push_back(impl_->record(
          timestamp, results::TradingOrderRecord{
                         .orderId = *orderId,
                         .revision = 2,
                         .ocoGroupId = std::nullopt,
                         .replacesOrderId = std::nullopt,
                         .role = role,
                         .side = protectionSide,
                         .type = role == results::TradingOrderRole::stopLoss
                                     ? results::TradingOrderType::stop
                                     : results::TradingOrderType::limit,
                         .quantityShares = std::nullopt,
                         .activationBarIndex = index + 1U,
                         .status = results::TradingOrderStatus::canceled,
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
          timestamp, results::TradingOrderRecord{
                         .orderId = orderId,
                         .revision = 1,
                         .ocoGroupId = group,
                         .replacesOrderId = oldStop,
                         .role = results::TradingOrderRole::stopLoss,
                         .side = protectionSide,
                         .type = results::TradingOrderType::stop,
                         .quantityShares = protectionQuantity,
                         .activationBarIndex = index + 1U,
                         .status = results::TradingOrderStatus::working,
                         .reason = std::nullopt,
                     }));
    }
    if (takeProfitNanodollars.has_value()) {
      const auto orderId = impl_->newOrderId();
      impl_->targetOrderId = orderId;
      records.push_back(impl_->record(
          timestamp, results::TradingOrderRecord{
                         .orderId = orderId,
                         .revision = 1,
                         .ocoGroupId = group,
                         .replacesOrderId = oldTarget,
                         .role = results::TradingOrderRole::takeProfit,
                         .side = protectionSide,
                         .type = results::TradingOrderType::limit,
                         .quantityShares = protectionQuantity,
                         .activationBarIndex = index + 1U,
                         .status = results::TradingOrderStatus::working,
                         .reason = std::nullopt,
                     }));
    }
  }
  return impl_->append(std::move(records));
}

namespace {
constexpr results::TradingOrderType
orderTypeForRole(const results::TradingOrderRole role) {
  using Role = results::TradingOrderRole;
  switch (role) {
  case Role::stopLoss:
    return results::TradingOrderType::stop;
  case Role::takeProfit:
    return results::TradingOrderType::limit;
  default:
    return results::TradingOrderType::market;
  }
}

struct FilledOrder final {
  std::string orderId;
  results::TradingOrderRole role = results::TradingOrderRole::entry;
  results::OrderSide side = results::OrderSide::sell;
};
} // namespace

void TradingSession::Impl::recordProtectionCancellations(
    const FilledOrder &filledOrder, const std::size_t index,
    std::vector<results::TradingRecord> &records) {
  const auto &bar = bars[index];
  const auto pending = workingOrderId;
  if (pending.has_value() && *pending != filledOrder.orderId) {
    records.push_back(
        record(bar.ts, results::TradingOrderRecord{
                           .orderId = *pending,
                           .revision = 2,
                           .ocoGroupId = std::nullopt,
                           .replacesOrderId = std::nullopt,
                           .role = workingOrderRole,
                           .side = workingOrderSide,
                           .type = results::TradingOrderType::market,
                           .quantityShares = std::nullopt,
                           .activationBarIndex = index,
                           .status = results::TradingOrderStatus::canceled,
                           .reason = "ProtectiveExitTookPriority",
                       }));
  }
  {
    const auto sibling = filledOrder.role == results::TradingOrderRole::stopLoss
                             ? targetOrderId
                             : stopOrderId;
    if (sibling.has_value()) {
      records.push_back(record(
          bar.ts,
          results::TradingOrderRecord{
              .orderId = *sibling,
              .revision = 2,
              .ocoGroupId = std::nullopt,
              .replacesOrderId = std::nullopt,
              .role = filledOrder.role == results::TradingOrderRole::stopLoss
                          ? results::TradingOrderRole::takeProfit
                          : results::TradingOrderRole::stopLoss,
              .side = filledOrder.side,
              .type = filledOrder.role == results::TradingOrderRole::stopLoss
                          ? results::TradingOrderType::limit
                          : results::TradingOrderType::stop,
              .quantityShares = std::nullopt,
              .activationBarIndex = index,
              .status = results::TradingOrderStatus::canceled,
              .reason = "OcoSiblingFilled",
          }));
    }
  }
}

core::Result<void> TradingSession::Impl::recordExecutionFill(
    const results::TradingFillReason fillReason,
    const engine::BacktestFill &fill, const std::size_t index,
    std::vector<results::TradingRecord> &records) {
  using FillReason = results::TradingFillReason;
  const auto &bar = bars[index];
  auto orderId = workingOrderId;
  const bool isBuy = fill.side == engine::BacktestOrderSide::buy;
  auto orderRole = workingOrderRole;
  const bool protectiveExit = fillReason != FillReason::nextBarOpen;
  if (protectiveExit) {
    const bool isStop = fillReason == FillReason::stopOpenGap ||
                        fillReason == FillReason::stopTouch;
    orderId = isStop ? stopOrderId : targetOrderId;
    orderRole = isStop ? results::TradingOrderRole::stopLoss
                       : results::TradingOrderRole::takeProfit;
  }
  if (!orderId.has_value()) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Simulated Trading fill has no matching order");
  }
  const auto orderSide =
      isBuy ? results::OrderSide::buy : results::OrderSide::sell;
  records.push_back(
      record(bar.ts, results::TradingOrderRecord{
                         .orderId = *orderId,
                         .revision = 2,
                         .ocoGroupId = std::nullopt,
                         .replacesOrderId = std::nullopt,
                         .role = orderRole,
                         .side = orderSide,
                         .type = orderTypeForRole(orderRole),
                         .quantityShares = fill.quantityShares,
                         .activationBarIndex = index,
                         .status = results::TradingOrderStatus::filled,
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
      bar.ts, results::TradingFillRecord{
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
    recordProtectionCancellations(
        {.orderId = *orderId, .role = orderRole, .side = orderSide}, index,
        records);
  } else if (orderRole == results::TradingOrderRole::discretionaryExit) {
    for (const auto &[protectionId, role, type] :
         {std::tuple{stopOrderId, results::TradingOrderRole::stopLoss,
                     results::TradingOrderType::stop},
          std::tuple{targetOrderId, results::TradingOrderRole::takeProfit,
                     results::TradingOrderType::limit}}) {
      if (protectionId.has_value()) {
        records.push_back(
            record(bar.ts, results::TradingOrderRecord{
                               .orderId = *protectionId,
                               .revision = 2,
                               .ocoGroupId = std::nullopt,
                               .replacesOrderId = std::nullopt,
                               .role = role,
                               .side = orderSide,
                               .type = type,
                               .quantityShares = std::nullopt,
                               .activationBarIndex = index,
                               .status = results::TradingOrderStatus::canceled,
                               .reason = "PositionClosed",
                           }));
      }
    }
  }
  workingOrderId.reset();
  workingOrderRole = results::TradingOrderRole::entry;
  workingOrderSide = results::OrderSide::buy;
  stopOrderId.reset();
  targetOrderId.reset();
  ocoGroupId.reset();

  return {};
}

core::Result<void>
TradingSession::Impl::recordAdvance(const engine::TradingSnapshot &after) {
  const auto index = after.currentBarIndex;
  const auto &bar = bars[index];
  std::vector<results::TradingRecord> records;
  if (!after.newFills.empty()) {
    const auto recorded =
        recordExecutionFill(after.protectiveFillReason.value_or(
                                results::TradingFillReason::nextBarOpen),
                            after.newFills.front(), index, records);
    if (!recorded.ok()) {
      return recorded.error();
    }
  } else if (const auto pending = workingOrderId;
             after.lastOrderRejectedInsufficientCash && pending.has_value()) {
    records.push_back(
        record(bar.ts, results::TradingOrderRecord{
                           .orderId = *pending,
                           .revision = 2,
                           .ocoGroupId = std::nullopt,
                           .replacesOrderId = std::nullopt,
                           .role = results::TradingOrderRole::entry,
                           .side = workingOrderSide,
                           .type = results::TradingOrderType::market,
                           .quantityShares = std::nullopt,
                           .activationBarIndex = index,
                           .status = results::TradingOrderStatus::rejected,
                           .reason = "InsufficientCashAtExecution",
                       }));
    workingOrderId.reset();
  } else {
    workingOrderId.reset();
  }
  if (after.protectionAmbiguityWarning) {
    records.push_back(record(
        bar.ts,
        results::TradingWarningRecord{
            .sourceBarIndex = index,
            .code = "ambiguous-protection",
            .text = "Stop and target were both touched; the stop executed"}));
  }
  records.push_back(record(bar.ts, toPortfolioRecord(after)));
  if (!after.hasNextBar) {
    terminalStatus = results::RunStatus::completed;
    terminalReason = "DataExhausted";
    records.push_back(record(
        bar.ts, results::TradingTerminalRecord{
                    .reason = results::TradingTerminalReason::dataExhausted,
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

core::Result<TradingAccount> TradingSession::advance() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto advanced = impl_->execution->advance();
  if (!advanced.ok()) {
    return advanced.error();
  }
  if (impl_->writer) {
    const auto recorded = impl_->recordAdvance(advanced.value());
    if (!recorded.ok()) {
      return recorded.error();
    }
  }
  return toAccount(advanced.value());
}

core::Result<TradingAccount> TradingSession::end() {
  if (impl_->persistenceFailed) {
    return core::makeError(
        core::ErrorCode::internal,
        "Simulated Trading recording failed; execution is paused");
  }
  auto ended = impl_->execution->end();
  if (!ended.ok()) {
    return ended.error();
  }
  if (impl_->writer) {
    const auto index = ended.value().currentBarIndex;
    const auto timestamp = impl_->bars[index].ts;
    std::vector<results::TradingRecord> records;
    auto endAction = actionRecord(impl_->nextActionOrdinal++, index,
                                  results::TradingActionKind::endSession);
    endAction.effectiveBarIndex = index;
    records.push_back(impl_->record(timestamp, std::move(endAction)));
    if (const auto pending = impl_->workingOrderId; pending.has_value()) {
      records.push_back(impl_->record(
          timestamp, results::TradingOrderRecord{
                         .orderId = *pending,
                         .revision = 2,
                         .ocoGroupId = std::nullopt,
                         .replacesOrderId = std::nullopt,
                         .role = impl_->workingOrderRole,
                         .side = impl_->workingOrderSide,
                         .type = results::TradingOrderType::market,
                         .quantityShares = std::nullopt,
                         .activationBarIndex = index + 1U,
                         .status = results::TradingOrderStatus::canceled,
                         .reason = "EndOfRun",
                     }));
    }
    for (const auto &[orderId, role] :
         {std::pair{impl_->stopOrderId, results::TradingOrderRole::stopLoss},
          std::pair{impl_->targetOrderId,
                    results::TradingOrderRole::takeProfit}}) {
      if (orderId.has_value()) {
        records.push_back(impl_->record(
            timestamp, results::TradingOrderRecord{
                           .orderId = *orderId,
                           .revision = 2,
                           .ocoGroupId = std::nullopt,
                           .replacesOrderId = std::nullopt,
                           .role = role,
                           .side = ended.value().account.positionShares > 0
                                       ? results::OrderSide::sell
                                       : results::OrderSide::buy,
                           .type = role == results::TradingOrderRole::stopLoss
                                       ? results::TradingOrderType::stop
                                       : results::TradingOrderType::limit,
                           .quantityShares = std::nullopt,
                           .activationBarIndex = index + 1U,
                           .status = results::TradingOrderStatus::canceled,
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
        timestamp, results::TradingTerminalRecord{
                       .reason = results::TradingTerminalReason::userEnded,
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

core::Result<results::FinalizedResult> TradingSession::save() {
  if (!impl_->writer || !impl_->resultStore) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading session is not recorded");
  }
  auto finalized = impl_->finalizeDraft();
  if (!finalized.ok()) {
    return finalized.error();
  }
  return impl_->resultStore->publishDraft(impl_->writer->resultId());
}

core::Result<void> TradingSession::discard() {
  if (!impl_->writer || !impl_->resultStore || !impl_->draftFinalized) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading session has no finished draft");
  }
  return impl_->resultStore->discardDraft(impl_->writer->resultId());
}

const std::string &TradingSession::resultId() const noexcept {
  static const std::string empty;
  return impl_->writer ? impl_->writer->resultId() : empty;
}

TradingAccount TradingSession::snapshot() const {
  return impl_->writer ? impl_->acknowledgedAccount
                       : toAccount(impl_->execution->snapshot());
}

bool TradingSession::persistenceFailed() const noexcept {
  return impl_->persistenceFailed;
}

core::Result<TradingData>
loadTradingData(const TradingDataRequest &request,
                const core::CancellationToken &cancellation) {
  if (request.symbol.empty()) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading symbol is empty");
  }
  auto reader = data::ReleaseSnapshotReader::openForSymbols(
      request.dataStore, request.snapshotId, {request.symbol}, cancellation);
  if (!reader.ok()) {
    return reader.error();
  }
  if (reader.value()->summary().profile ==
      data::snapshotProfileName(data::SnapshotProfile::yahooRegularSession)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading does not support "
                           "yahooRegularSession research snapshots");
  }
  if (reader.value()->summary().timeframe != "ohlcv-1h") {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Simulated Trading requires an hourly snapshot");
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
        "Simulated Trading snapshot has no bars for the symbol");
  }
  TradingData dataSnapshot{.bars = {},
                           .identity = selection.value().identity,
                           .researchWarning =
                               reader.value()->researchWarning()};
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

core::Result<std::vector<TradingSavedSession>>
listTradingSessions(const std::filesystem::path &resultStorePath,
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
  std::vector<TradingSavedSession> sessions;
  const auto addTradingSessions = [&sessions](const auto &summaries,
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
  addTradingSessions(saved.value(), false);
  addTradingSessions(drafts.value(), true);
  std::ranges::sort(sessions, [](const auto &left, const auto &right) {
    if (left.summary.savedUtcMillis != right.summary.savedUtcMillis) {
      return left.summary.savedUtcMillis > right.summary.savedUtcMillis;
    }
    return left.summary.resultId < right.summary.resultId;
  });
  return sessions;
}

core::Result<TradingSessionReview>
openTradingSession(const std::filesystem::path &resultStorePath,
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
  if (!opened.value().result.trading.has_value() ||
      opened.value().result.schemaVersion != 4) {
    return core::makeError(core::ErrorCode::schemaMismatch,
                           "Result is not a Simulated Trading session");
  }
  return TradingSessionReview{.opened = std::move(opened).value(),
                              .isDraft = isDraft};
}

core::Result<results::FinalizedResult>
publishTradingDraft(const std::filesystem::path &resultStorePath,
                    const std::filesystem::path &dataStorePath,
                    const std::string &resultId) {
  auto store = results::ResultStore::open(resultStorePath, dataStorePath);
  if (!store.ok()) {
    return store.error();
  }
  return store.value()->publishDraft(resultId);
}

core::Result<void>
discardTradingDraft(const std::filesystem::path &resultStorePath,
                    const std::filesystem::path &dataStorePath,
                    const std::string &resultId) {
  auto store = results::ResultStore::open(resultStorePath, dataStorePath);
  if (!store.ok()) {
    return store.error();
  }
  return store.value()->discardDraft(resultId);
}

core::Result<TradingStart>
resolveTradingDate(const std::span<const core::Bar> bars,
                   const core::Timestamp requestedUtcDate) {
  if (std::chrono::floor<std::chrono::days>(requestedUtcDate) !=
      requestedUtcDate) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Requested Simulated Trading date must be UTC midnight");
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

core::Result<TradingStart>
chooseRandomTradingDay(const std::span<const core::Bar> bars,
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

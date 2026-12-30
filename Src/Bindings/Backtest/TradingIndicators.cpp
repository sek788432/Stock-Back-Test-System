#include "Bte/Bindings/TradingIndicators.h"

#include "Bte/Indicators/StreamingIndicator.h"

#include <algorithm> // IWYU pragma: keep
#include <chrono>    // IWYU pragma: keep
#include <compare>
#include <optional>
#include <string> // IWYU pragma: keep
#include <unordered_map>
#include <utility>

namespace bte::bindings {
namespace {

using indicators::IndicatorDefinition;
using indicators::IndicatorKind;
using indicators::IndicatorOutput;

struct OutputDefinition final {
  TradingIndicatorOutput output = TradingIndicatorOutput::value;
  IndicatorDefinition definition;
};

core::Result<std::vector<OutputDefinition>>
outputsFor(const TradingIndicatorId indicatorId) {
  switch (indicatorId) {
  case TradingIndicatorId::sma20:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::value,
         {.kind = IndicatorKind::sma, .period = 20}}};
  case TradingIndicatorId::sma50:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::value,
         {.kind = IndicatorKind::sma, .period = 50}}};
  case TradingIndicatorId::ema20:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::value,
         {.kind = IndicatorKind::ema, .period = 20}}};
  case TradingIndicatorId::bollinger20:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::upper,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::upper}},
        {TradingIndicatorOutput::middle,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::middle}},
        {TradingIndicatorOutput::lower,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::lower}}};
  case TradingIndicatorId::macd:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::value,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::value}},
        {TradingIndicatorOutput::signal,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::signal}},
        {TradingIndicatorOutput::histogram,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::histogram}}};
  case TradingIndicatorId::rsi14:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::value,
         {.kind = IndicatorKind::rsi, .period = 14}}};
  case TradingIndicatorId::stochastic14:
    return std::vector<OutputDefinition>{
        {TradingIndicatorOutput::percentK,
         {.kind = IndicatorKind::stochastic,
          .period = 14,
          .output = IndicatorOutput::percentK}},
        {TradingIndicatorOutput::percentD,
         {.kind = IndicatorKind::stochastic,
          .period = 14,
          .signalPeriod = 3,
          .output = IndicatorOutput::percentD}}};
  }
  return core::makeError(core::ErrorCode::invalidArgument,
                         "Simulated Trading indicator is unknown");
}

} // namespace

struct TradingIndicators::Impl final {
  struct Stream final {
    TradingIndicatorOutput output = TradingIndicatorOutput::value;
    indicators::StreamingIndicator indicator;
  };
  struct Group final {
    std::vector<Stream> streams;
  };

  std::vector<core::Bar> reachedHistory;
  std::unordered_map<TradingIndicatorId, Group> groups;
  core::Timestamp latestTimestamp;
};

TradingIndicators::TradingIndicators(std::unique_ptr<Impl> impl)
    : impl_{std::move(impl)} {}

TradingIndicators::~TradingIndicators() = default;

core::Result<std::unique_ptr<TradingIndicators>>
TradingIndicators::start(const std::span<const core::Bar> history,
                         const std::size_t startBarIndex,
                         const std::size_t maximumSeedBars) {
  if (history.empty() || startBarIndex >= history.size() ||
      maximumSeedBars == 0U) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading indicator seed range is invalid");
  }
  const auto first =
      startBarIndex > maximumSeedBars ? startBarIndex - maximumSeedBars : 0U;
  auto impl = std::make_unique<Impl>();
  impl->reachedHistory.assign(
      history.begin() + static_cast<std::ptrdiff_t>(first),
      history.begin() + static_cast<std::ptrdiff_t>(startBarIndex + 1U));
  for (std::size_t index = 0; index < impl->reachedHistory.size(); ++index) {
    if (!impl->reachedHistory[index].isValid() ||
        (index > 0U && impl->reachedHistory[index - 1U].ts >=
                           impl->reachedHistory[index].ts)) {
      return core::makeError(core::ErrorCode::invalidArgument,
                             "Simulated Trading indicator seed is invalid");
    }
  }
  impl->latestTimestamp = history[startBarIndex].ts;
  return std::make_unique<TradingIndicators>(std::move(impl));
}

core::Result<std::vector<TradingIndicatorPoint>>
TradingIndicators::enable(const TradingIndicatorId indicatorId) {
  if (impl_->groups.contains(indicatorId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Simulated Trading indicator is already enabled");
  }
  auto definitions = outputsFor(indicatorId);
  if (!definitions.ok()) {
    return definitions.error();
  }
  Impl::Group group;
  group.streams.reserve(definitions.value().size());
  for (const auto &definition : definitions.value()) {
    auto indicator =
        indicators::StreamingIndicator::create(definition.definition);
    if (!indicator.ok()) {
      return indicator.error();
    }
    group.streams.push_back({.output = definition.output,
                             .indicator = std::move(indicator).value()});
  }
  std::vector<TradingIndicatorPoint> points;
  for (const auto &bar : impl_->reachedHistory) {
    for (auto &stream : group.streams) {
      auto value = stream.indicator.update(bar);
      if (!value.ok()) {
        return value.error();
      }
      if (const auto point = value.value(); point.has_value()) {
        points.push_back({.id = indicatorId,
                          .output = stream.output,
                          .timestamp = bar.ts,
                          .value = point->value});
      }
    }
  }
  impl_->groups.emplace(indicatorId, std::move(group));
  return points;
}

core::Result<std::vector<TradingIndicatorPoint>>
TradingIndicators::advance(const core::Bar &bar) {
  if (!bar.isValid() || bar.ts <= impl_->latestTimestamp) {
    return core::makeError(
        core::ErrorCode::invalidArgument,
        "Simulated Trading indicator bar is invalid or stale");
  }
  impl_->reachedHistory.push_back(bar);
  impl_->latestTimestamp = bar.ts;
  std::vector<TradingIndicatorPoint> points;
  for (auto &[indicatorId, group] : impl_->groups) {
    for (auto &stream : group.streams) {
      auto value = stream.indicator.update(bar);
      if (!value.ok()) {
        return value.error();
      }
      if (const auto point = value.value(); point.has_value()) {
        points.push_back({.id = indicatorId,
                          .output = stream.output,
                          .timestamp = bar.ts,
                          .value = point->value});
      }
    }
  }
  return points;
}

void TradingIndicators::disable(const TradingIndicatorId indicatorId) {
  impl_->groups.erase(indicatorId);
}

} // namespace bte::bindings

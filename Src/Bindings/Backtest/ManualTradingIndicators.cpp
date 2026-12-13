#include "Bte/Bindings/ManualTradingIndicators.h"

#include "Bte/Indicators/StreamingIndicator.h"

#include <compare>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>

namespace bte::bindings {
namespace {

using indicators::IndicatorDefinition;
using indicators::IndicatorKind;
using indicators::IndicatorOutput;

struct OutputDefinition final {
  ManualIndicatorOutput output = ManualIndicatorOutput::value;
  IndicatorDefinition definition;
};

core::Result<std::vector<OutputDefinition>>
outputsFor(const ManualIndicatorId indicatorId) {
  switch (indicatorId) {
  case ManualIndicatorId::sma20:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::value,
         {.kind = IndicatorKind::sma, .period = 20}}};
  case ManualIndicatorId::sma50:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::value,
         {.kind = IndicatorKind::sma, .period = 50}}};
  case ManualIndicatorId::ema20:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::value,
         {.kind = IndicatorKind::ema, .period = 20}}};
  case ManualIndicatorId::bollinger20:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::upper,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::upper}},
        {ManualIndicatorOutput::middle,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::middle}},
        {ManualIndicatorOutput::lower,
         {.kind = IndicatorKind::bollingerBands,
          .period = 20,
          .output = IndicatorOutput::lower}}};
  case ManualIndicatorId::macd:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::value,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::value}},
        {ManualIndicatorOutput::signal,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::signal}},
        {ManualIndicatorOutput::histogram,
         {.kind = IndicatorKind::macd,
          .period = 12,
          .secondaryPeriod = 26,
          .signalPeriod = 9,
          .output = IndicatorOutput::histogram}}};
  case ManualIndicatorId::rsi14:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::value,
         {.kind = IndicatorKind::rsi, .period = 14}}};
  case ManualIndicatorId::stochastic14:
    return std::vector<OutputDefinition>{
        {ManualIndicatorOutput::percentK,
         {.kind = IndicatorKind::stochastic,
          .period = 14,
          .output = IndicatorOutput::percentK}},
        {ManualIndicatorOutput::percentD,
         {.kind = IndicatorKind::stochastic,
          .period = 14,
          .signalPeriod = 3,
          .output = IndicatorOutput::percentD}}};
  }
  return core::makeError(core::ErrorCode::invalidArgument,
                         "Manual Trading indicator is unknown");
}

} // namespace

struct ManualTradingIndicators::Impl final {
  struct Stream final {
    ManualIndicatorOutput output = ManualIndicatorOutput::value;
    indicators::StreamingIndicator indicator;
  };
  struct Group final {
    std::vector<Stream> streams;
  };

  std::vector<core::Bar> reachedHistory;
  std::unordered_map<ManualIndicatorId, Group> groups;
  core::Timestamp latestTimestamp;
};

ManualTradingIndicators::ManualTradingIndicators(std::unique_ptr<Impl> impl)
    : impl_{std::move(impl)} {}

ManualTradingIndicators::~ManualTradingIndicators() = default;

core::Result<std::unique_ptr<ManualTradingIndicators>>
ManualTradingIndicators::start(const std::span<const core::Bar> history,
                               const std::size_t startBarIndex,
                               const std::size_t maximumSeedBars) {
  if (history.empty() || startBarIndex >= history.size() ||
      maximumSeedBars == 0U) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading indicator seed range is invalid");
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
                             "Manual Trading indicator seed is invalid");
    }
  }
  impl->latestTimestamp = history[startBarIndex].ts;
  return std::make_unique<ManualTradingIndicators>(std::move(impl));
}

core::Result<std::vector<ManualIndicatorPoint>>
ManualTradingIndicators::enable(const ManualIndicatorId indicatorId) {
  if (impl_->groups.contains(indicatorId)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading indicator is already enabled");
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
  std::vector<ManualIndicatorPoint> points;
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

core::Result<std::vector<ManualIndicatorPoint>>
ManualTradingIndicators::advance(const core::Bar &bar) {
  if (!bar.isValid() || bar.ts <= impl_->latestTimestamp) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Manual Trading indicator bar is invalid or stale");
  }
  impl_->reachedHistory.push_back(bar);
  impl_->latestTimestamp = bar.ts;
  std::vector<ManualIndicatorPoint> points;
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

void ManualTradingIndicators::disable(const ManualIndicatorId indicatorId) {
  impl_->groups.erase(indicatorId);
}

} // namespace bte::bindings

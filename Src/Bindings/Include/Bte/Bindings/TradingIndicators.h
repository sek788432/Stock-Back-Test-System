#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"

#include <chrono> // IWYU pragma: keep
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bte::bindings {

enum class TradingIndicatorId : std::uint8_t {
  sma20,
  sma50,
  ema20,
  bollinger20,
  macd,
  rsi14,
  stochastic14,
};

enum class TradingIndicatorOutput : std::uint8_t {
  value,
  signal,
  histogram,
  upper,
  middle,
  lower,
  percentK,
  percentD,
};

struct TradingIndicatorPoint final {
  TradingIndicatorId id = TradingIndicatorId::sma20;
  TradingIndicatorOutput output = TradingIndicatorOutput::value;
  core::Timestamp timestamp;
  double value = 0.0;

  bool operator==(const TradingIndicatorPoint &) const = default;
};

class TradingIndicators final {
private:
  struct Impl;

public:
  explicit TradingIndicators(std::unique_ptr<Impl> impl);
  ~TradingIndicators();
  TradingIndicators(const TradingIndicators &) = delete;
  TradingIndicators &operator=(const TradingIndicators &) = delete;
  TradingIndicators(TradingIndicators &&) = delete;
  TradingIndicators &operator=(TradingIndicators &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<TradingIndicators>>
  start(std::span<const core::Bar> history, std::size_t startBarIndex,
        std::size_t maximumSeedBars = 2'048U);
  [[nodiscard]] core::Result<std::vector<TradingIndicatorPoint>>
  enable(TradingIndicatorId indicatorId);
  [[nodiscard]] core::Result<std::vector<TradingIndicatorPoint>>
  advance(const core::Bar &bar);
  void disable(TradingIndicatorId indicatorId);

private:
  std::unique_ptr<Impl> impl_;
};

} // namespace bte::bindings

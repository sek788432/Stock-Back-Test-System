#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bte::bindings {

enum class ManualIndicatorId : std::uint8_t {
  sma20,
  sma50,
  ema20,
  bollinger20,
  macd,
  rsi14,
  stochastic14,
};

enum class ManualIndicatorOutput : std::uint8_t {
  value,
  signal,
  histogram,
  upper,
  middle,
  lower,
  percentK,
  percentD,
};

struct ManualIndicatorPoint final {
  ManualIndicatorId id = ManualIndicatorId::sma20;
  ManualIndicatorOutput output = ManualIndicatorOutput::value;
  core::Timestamp timestamp;
  double value = 0.0;

  bool operator==(const ManualIndicatorPoint &) const = default;
};

class ManualTradingIndicators final {
private:
  struct Impl;

public:
  explicit ManualTradingIndicators(std::unique_ptr<Impl> impl);
  ~ManualTradingIndicators();
  ManualTradingIndicators(const ManualTradingIndicators &) = delete;
  ManualTradingIndicators &operator=(const ManualTradingIndicators &) = delete;
  ManualTradingIndicators(ManualTradingIndicators &&) = delete;
  ManualTradingIndicators &operator=(ManualTradingIndicators &&) = delete;

  [[nodiscard]] static core::Result<std::unique_ptr<ManualTradingIndicators>>
  start(std::span<const core::Bar> history, std::size_t startBarIndex,
        std::size_t maximumSeedBars = 2'048U);
  [[nodiscard]] core::Result<std::vector<ManualIndicatorPoint>>
  enable(ManualIndicatorId indicatorId);
  [[nodiscard]] core::Result<std::vector<ManualIndicatorPoint>>
  advance(const core::Bar &bar);
  void disable(ManualIndicatorId indicatorId);

private:
  std::unique_ptr<Impl> impl_;
};

} // namespace bte::bindings

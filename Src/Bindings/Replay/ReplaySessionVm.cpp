#include "Bte/Bindings/ReplaySessionVm.h"

#include <algorithm>
#include <utility>

namespace bte::bindings {

ReplaySessionVm::ReplaySessionVm() = default;

ReplaySessionVm::~ReplaySessionVm() = default;

void ReplaySessionVm::setInitialCapital(const double initialCapital) {
  initialCapital_ = std::max(0.0, initialCapital);
}

double ReplaySessionVm::initialCapital() const noexcept {
  return initialCapital_;
}

void ReplaySessionVm::reset(std::vector<bte::core::Bar> bars) {
  bars_ = std::move(bars);
  rewind();
}

void ReplaySessionVm::rewind() noexcept {
  visibleBars_.clear();
  currentIndex_ = 0;
}

bool ReplaySessionVm::stepForward() {
  if (currentIndex_ >= bars_.size()) {
    return false;
  }

  visibleBars_.push_back(bars_[currentIndex_]);
  ++currentIndex_;
  return true;
}

bool ReplaySessionVm::stepBack() {
  if (currentIndex_ == 0U) {
    return false;
  }

  --currentIndex_;
  visibleBars_.resize(currentIndex_);
  return true;
}

const std::vector<bte::core::Bar> &
ReplaySessionVm::visibleBars() const noexcept {
  return visibleBars_;
}

std::size_t ReplaySessionVm::currentIndex() const noexcept {
  return currentIndex_;
}

std::size_t ReplaySessionVm::totalBars() const noexcept { return bars_.size(); }

int ReplaySessionVm::progressPercent() const noexcept {
  if (bars_.empty()) {
    return 0;
  }

  const auto percent = static_cast<int>((currentIndex_ * 100) / bars_.size());
  return currentIndex_ == 0 ? 0 : std::max(1, percent);
}

ReplayPortfolioSnapshot ReplaySessionVm::portfolioSnapshot() const noexcept {
  return makePortfolioSnapshot();
}

ReplayPortfolioSnapshot
ReplaySessionVm::makePortfolioSnapshot() const noexcept {
  constexpr auto position = 0.0;
  const auto hasLastPrice = !visibleBars_.empty();
  const auto lastPrice = hasLastPrice ? visibleBars_.back().close : 0.0;
  const auto marketValue = position * lastPrice;
  const auto equity = initialCapital_ + marketValue;

  return ReplayPortfolioSnapshot{
      .cash = initialCapital_,
      .position = position,
      .marketValue = marketValue,
      .equity = equity,
      .pnl = equity - initialCapital_,
      .realizedPnl = 0.0,
      .unrealizedPnl = equity - initialCapital_,
      .lastPrice = lastPrice,
      .hasLastPrice = hasLastPrice,
  };
}

} // namespace bte::bindings

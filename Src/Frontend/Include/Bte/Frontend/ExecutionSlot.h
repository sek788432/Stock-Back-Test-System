#pragma once

#include <mutex>

namespace bte::frontend {

// Serializes Engine execution shared by Backtest and Simulated Trading.
class ExecutionSlot final {
public:
  [[nodiscard]] bool tryAcquire(const void *owner) {
    if (owner == nullptr) {
      return false;
    }
    const std::lock_guard lock{mutex_};
    if (owner_ != nullptr && owner_ != owner) {
      return false;
    }
    owner_ = owner;
    return true;
  }

  void release(const void *owner) {
    const std::lock_guard lock{mutex_};
    if (owner_ == owner) {
      owner_ = nullptr;
    }
  }

private:
  std::mutex mutex_;
  const void *owner_ = nullptr;
};

} // namespace bte::frontend

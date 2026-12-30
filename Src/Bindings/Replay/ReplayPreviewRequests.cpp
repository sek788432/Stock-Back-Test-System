#include "Bte/Bindings/ReplayPreviewRequests.h"

#include "Bte/Bindings/ReplayDataLoader.h"
#include "Bte/Core/Cancellation.h"

#if defined(BTE_ENABLE_TEST_HOOKS)
#include "ReplayPreviewRequestsTestHooks.h"
#endif

#include <QFuture>
#include <QTimer>
#include <QtConcurrentRun>

#if defined(__linux__)
#include <algorithm>
#include <type_traits>
#else
#include <string>
#include <tuple>
#endif
#include <atomic>
#include <cstdint>
#include <memory>
#if defined(BTE_ENABLE_TEST_HOOKS)
#include <thread>
#endif
#include <utility>
#include <vector>

namespace bte::bindings {
namespace {

#if defined(BTE_ENABLE_TEST_HOOKS)
std::atomic_bool blockNextPreview = false;
std::atomic_bool previewWorkerStarted = false;
std::atomic_uint64_t previewRequestCount = 0;
#endif

} // namespace

#if defined(BTE_ENABLE_TEST_HOOKS)
namespace testing {

void blockNextReplayPreviewUntilCancelled() noexcept {
  previewWorkerStarted.store(false);
  blockNextPreview.store(true);
}

bool replayPreviewWorkerStarted() noexcept {
  return previewWorkerStarted.load();
}

std::uint64_t replayPreviewRequestCount() noexcept {
  return previewRequestCount.load();
}

void clearReplayPreviewRequestHooks() noexcept {
  blockNextPreview.store(false);
  previewWorkerStarted.store(false);
  previewRequestCount.store(0);
}

} // namespace testing
#endif

struct ReplayPreviewRequests::Impl final {
  core::CancellationSource cancellation;
  std::atomic_uint64_t generation = 0;
  std::vector<QFuture<void>> futures;

  void prune() {
    std::erase_if(futures, [](const QFuture<void> &future) {
      return future.isFinished();
    });
  }
};

ReplayPreviewRequests::ReplayPreviewRequests(QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {}

ReplayPreviewRequests::~ReplayPreviewRequests() {
  cancel();
  for (auto &future : impl_->futures) {
    future.waitForFinished();
  }
}

std::uint64_t ReplayPreviewRequests::request(QString symbol, QString schemaName,
                                             QDate start, QDate end,
                                             PreviewCallback callback) {
#if defined(BTE_ENABLE_TEST_HOOKS)
  ++previewRequestCount;
#endif
  cancel();
  impl_->prune();
  impl_->cancellation = core::CancellationSource{};
  const auto token = impl_->cancellation.token();
  const auto generation = ++impl_->generation;
  auto *const owner = this;
  impl_->futures.push_back(
      QtConcurrent::run([owner, generation, token, symbol = std::move(symbol),
                         schemaName = std::move(schemaName), start, end,
                         callback = std::move(callback)]() mutable {
#if defined(BTE_ENABLE_TEST_HOOKS)
        if (blockNextPreview.exchange(false)) {
          previewWorkerStarted.store(true);
          while (!token.isCancellationRequested()) {
            std::this_thread::yield();
          }
        }
#endif
        const auto load = [&]() -> PreviewResult {
          try {
            return loadBacktestBars(symbol, schemaName, start, end, token);
          } catch (...) {
            return core::makeError(
                core::ErrorCode::internal,
                "Replay preview request failed unexpectedly");
          }
        };
        auto result = std::make_shared<PreviewResult>(load());
        QTimer::singleShot(0, owner,
                           [owner, generation, callback = std::move(callback),
                            result]() mutable {
                             if (generation ==
                                 owner->impl_->generation.load()) {
                               callback(std::move(*result));
                             }
                           });
      }));
  return generation;
}

void ReplayPreviewRequests::cancel() noexcept {
  impl_->cancellation.requestCancellation();
  ++impl_->generation;
}

} // namespace bte::bindings

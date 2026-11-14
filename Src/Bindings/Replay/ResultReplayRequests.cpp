#include "Bte/Bindings/ResultReplayRequests.h"

#include "Bte/Core/Cancellation.h"
#include "Bte/Results/ResultStore.h"

#if defined(BTE_ENABLE_TEST_HOOKS)
#include "ResultReplayRequestsTestHooks.h"
#endif

#include <QFuture>
#include <QTimer>
#include <QtConcurrentRun>

#include <algorithm> // IWYU pragma: keep
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#if defined(BTE_ENABLE_TEST_HOOKS)
#include <thread>
#endif
#include <tuple>       // IWYU pragma: keep
#include <type_traits> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace bte::bindings {
namespace {

#if defined(BTE_ENABLE_TEST_HOOKS)
std::atomic_bool blockNextOpen = false;
std::atomic_bool throwNextCatalog = false;
std::atomic_bool openWorkerStarted = false;
std::atomic_uint64_t catalogRequestCount = 0;
#endif

} // namespace

#if defined(BTE_ENABLE_TEST_HOOKS)
namespace testing {

void throwNextReplayCatalogRequest() noexcept { throwNextCatalog.store(true); }

void blockNextResultOpenUntilCancelled() noexcept {
  openWorkerStarted.store(false);
  blockNextOpen.store(true);
}

bool resultOpenWorkerStarted() noexcept { return openWorkerStarted.load(); }

std::uint64_t resultCatalogRequestCount() noexcept {
  return catalogRequestCount.load();
}

void clearResultReplayRequestHooks() noexcept {
  throwNextCatalog.store(false);
  blockNextOpen.store(false);
  openWorkerStarted.store(false);
}

} // namespace testing
#endif

struct ResultReplayRequests::Impl final {
  std::filesystem::path resultStore;
  std::filesystem::path dataStore;
  core::CancellationSource cancellation;
  std::atomic_uint64_t generation = 0;
  std::vector<QFuture<void>> futures;

  void prune() {
    std::erase_if(futures, [](const QFuture<void> &future) {
      return future.isFinished();
    });
  }
};

ResultReplayRequests::ResultReplayRequests(std::filesystem::path resultStore,
                                           std::filesystem::path dataStore,
                                           QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
  impl_->resultStore = std::move(resultStore);
  impl_->dataStore = std::move(dataStore);
}

ResultReplayRequests::~ResultReplayRequests() {
  cancel();
  // Workers capture this as their QObject context. Keep the object alive until
  // each worker has either queued its guarded callback or observed
  // cancellation.
  for (auto &future : impl_->futures) {
    future.waitForFinished();
  }
}

std::uint64_t ResultReplayRequests::requestCatalog(CatalogCallback callback) {
#if defined(BTE_ENABLE_TEST_HOOKS)
  ++catalogRequestCount;
#endif
  cancel();
  impl_->prune();
  impl_->cancellation = core::CancellationSource{};
  const auto token = impl_->cancellation.token();
  const auto generation = ++impl_->generation;
  auto *const owner = this;
  impl_->futures.push_back(QtConcurrent::run([owner, generation, token,
                                              callback = std::move(callback),
                                              resultStore = impl_->resultStore,
                                              dataStore =
                                                  impl_->dataStore]() mutable {
    const auto loadCatalog = [&]() -> CatalogResult {
#if defined(BTE_ENABLE_TEST_HOOKS)
      if (throwNextCatalog.exchange(false)) {
        throw std::runtime_error{"Injected Replay catalog failure"};
      }
#endif
      auto store = results::ResultStore::open(resultStore, dataStore, token);
      if (!store.ok()) {
        return store.error();
      }
      auto entries = store.value()->list(token);
      if (!entries.ok()) {
        return entries.error();
      }
      return makeResultCatalogSnapshot(std::move(entries).value(),
                                       store.value()->recoveryNotices());
    };
    const auto execute = [&]() -> CatalogResult {
      try {
        return loadCatalog();
      } catch (...) {
        return core::makeError(core::ErrorCode::internal,
                               "Replay catalog request failed unexpectedly");
      }
    };
    auto result = std::make_shared<CatalogResult>(execute());
    QTimer::singleShot(
        0, owner,
        [owner, generation, callback = std::move(callback), result]() mutable {
          if (generation == owner->impl_->generation.load()) {
            callback(std::move(*result));
          }
        });
  }));
  return generation;
}

std::uint64_t
ResultReplayRequests::requestOpen(std::string resultId,
                                  const ResultReplayTimeframe timeframe,
                                  OpenCallback callback) {
  cancel();
  impl_->prune();
  impl_->cancellation = core::CancellationSource{};
  const auto token = impl_->cancellation.token();
  const auto generation = ++impl_->generation;
  auto *const owner = this;
  impl_->futures.push_back(QtConcurrent::run(
      [owner, generation, token, callback = std::move(callback),
       resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       resultId = std::move(resultId), timeframe]() mutable {
#if defined(BTE_ENABLE_TEST_HOOKS)
        if (blockNextOpen.exchange(false)) {
          openWorkerStarted.store(true);
          while (!token.isCancellationRequested()) {
            std::this_thread::yield();
          }
        }
#endif
        const auto execute = [&]() -> OpenResult {
          try {
            auto opened = ResultReplay::open(resultStore, dataStore, resultId,
                                             timeframe, token);
            return opened.ok() ? OpenResult{std::shared_ptr<ResultReplay>{
                                     std::move(opened).value()}}
                               : OpenResult{opened.error()};
          } catch (...) {
            return core::makeError(core::ErrorCode::internal,
                                   "Replay open request failed unexpectedly");
          }
        };
        auto result = std::make_shared<OpenResult>(execute());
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

void ResultReplayRequests::cancel() noexcept {
  impl_->cancellation.requestCancellation();
  ++impl_->generation;
}

} // namespace bte::bindings

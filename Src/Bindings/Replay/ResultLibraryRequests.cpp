#include "Bte/Bindings/ResultLibraryRequests.h"

#include "Bte/Core/Cancellation.h"

#if defined(BTE_ENABLE_TEST_HOOKS)
#include "ResultLibraryRequestsTestHooks.h"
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
#include <tuple> // IWYU pragma: keep
#include <utility>
#include <vector>

// QtConcurrent's instantiated argument types have this provider in libstdc++.
#if defined(__GLIBCXX__)
#include <iosfwd>
#include <type_traits>
#endif

namespace bte::bindings {

#if defined(BTE_ENABLE_TEST_HOOKS)
namespace {
std::atomic_bool blockNextDetails = false;
std::atomic_bool throwNextRequest = false;
std::atomic_bool pauseNextMutation = false;
std::atomic_bool mutationPaused = false;
std::atomic_bool releaseMutation = false;
std::atomic_bool failMutation = false;
std::atomic_bool detailsWorkerStarted = false;
std::atomic_bool blockNextCancellationBoundary = false;
std::atomic_bool cancellationBoundaryWorkerStarted = false;
std::atomic_bool cancellationBoundaryWorkerFinished = false;

void waitAtCancellationBoundary(const core::CancellationToken &token) noexcept {
  if (!blockNextCancellationBoundary.exchange(false)) {
    return;
  }
  cancellationBoundaryWorkerStarted.store(true);
  while (!token.isCancellationRequested()) {
    std::this_thread::yield();
  }
  cancellationBoundaryWorkerFinished.store(true);
}
} // namespace

namespace testing {

void throwNextLibraryRequest() noexcept { throwNextRequest.store(true); }

void pauseNextLibraryMutation(const bool fail) noexcept {
  mutationPaused.store(false);
  releaseMutation.store(false);
  failMutation.store(fail);
  pauseNextMutation.store(true);
}

bool libraryMutationPaused() noexcept { return mutationPaused.load(); }
void releaseLibraryMutation() noexcept { releaseMutation.store(true); }

void blockNextLibraryDetailsUntilCancelled() noexcept {
  detailsWorkerStarted.store(false);
  blockNextDetails.store(true);
}

bool libraryDetailsWorkerStarted() noexcept {
  return detailsWorkerStarted.load();
}

void blockNextLibraryCancellationBoundaryUntilCancelled() noexcept {
  cancellationBoundaryWorkerStarted.store(false);
  cancellationBoundaryWorkerFinished.store(false);
  blockNextCancellationBoundary.store(true);
}

bool libraryCancellationBoundaryWorkerStarted() noexcept {
  return cancellationBoundaryWorkerStarted.load();
}

bool libraryCancellationBoundaryWorkerFinished() noexcept {
  return cancellationBoundaryWorkerFinished.load();
}

void clearResultLibraryRequestHooks() noexcept {
  throwNextRequest.store(false);
  pauseNextMutation.store(false);
  releaseMutation.store(true);
  blockNextDetails.store(false);
  detailsWorkerStarted.store(false);
  blockNextCancellationBoundary.store(false);
  cancellationBoundaryWorkerStarted.store(false);
  cancellationBoundaryWorkerFinished.store(false);
}

} // namespace testing
#endif

struct ResultLibraryRequests::Impl final {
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

  template <typename ResultType, typename Work>
  std::uint64_t request(QObject *owner, Work work,
                        std::function<void(ResultType)> callback) {
    cancellation.requestCancellation();
    prune();
    cancellation = core::CancellationSource{};
    const auto token = cancellation.token();
    const auto currentGeneration = ++generation;
    futures.push_back(QtConcurrent::run(
        [this, owner, currentGeneration, token, work = std::move(work),
         callback = std::move(callback)]() mutable {
          const auto execute = [&]() -> ResultType {
            try {
#if defined(BTE_ENABLE_TEST_HOOKS)
              if (throwNextRequest.exchange(false)) {
                throw std::runtime_error{"Injected Result request failure"};
              }
#endif
              return work(token);
            } catch (...) {
              return core::makeError(core::ErrorCode::internal,
                                     "Result request failed unexpectedly");
            }
          };
          auto result = std::make_shared<ResultType>(execute());
          QTimer::singleShot(0, owner,
                             [this, currentGeneration,
                              callback = std::move(callback),
                              result]() mutable {
                               if (currentGeneration == generation.load()) {
                                 callback(std::move(*result));
                               }
                             });
        }));
    return currentGeneration;
  }
};

ResultLibraryRequests::ResultLibraryRequests(std::filesystem::path resultStore,
                                             std::filesystem::path dataStore,
                                             QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
  impl_->resultStore = std::move(resultStore);
  impl_->dataStore = std::move(dataStore);
}

ResultLibraryRequests::~ResultLibraryRequests() {
  cancel();
  for (auto &future : impl_->futures) {
    future.waitForFinished();
  }
}

std::uint64_t ResultLibraryRequests::requestCatalog(const bool trash,
                                                    CatalogCallback callback) {
  return impl_->request<CatalogResult>(
      this,
      [resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       trash](const core::CancellationToken &token) -> CatalogResult {
        auto store = results::ResultStore::open(resultStore, dataStore, token);
        if (!store.ok()) {
          return store.error();
        }
#if defined(BTE_ENABLE_TEST_HOOKS)
        waitAtCancellationBoundary(token);
#endif
        auto entries = trash ? store.value()->listTrash(token)
                             : store.value()->list(token);
        if (!entries.ok()) {
          return entries.error();
        }
        return makeResultCatalogSnapshot(std::move(entries).value(),
                                         store.value()->recoveryNotices());
      },
      std::move(callback));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

std::uint64_t ResultLibraryRequests::requestDetails(std::string resultId,
                                                    DetailsCallback callback) {
  return impl_->request<DetailsResult>(
      this,
      [resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       resultId = std::move(resultId)](
          const core::CancellationToken &token) -> DetailsResult {
#if defined(BTE_ENABLE_TEST_HOOKS)
        if (blockNextDetails.exchange(false)) {
          detailsWorkerStarted.store(true);
          while (!token.isCancellationRequested()) {
            std::this_thread::yield();
          }
        }
#endif
        auto store = results::ResultStore::open(resultStore, dataStore, token);
        if (!store.ok()) {
          return store.error();
        }
        return store.value()->openResult(resultId, token);
      },
      std::move(callback));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

std::uint64_t
ResultLibraryRequests::requestMoveToTrash(std::string resultId,
                                          ActionCallback callback) {
  return impl_->request<ActionResult>(
      this,
      [resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       resultId = std::move(resultId)](
          const core::CancellationToken &token) -> ActionResult {
        auto store = results::ResultStore::open(resultStore, dataStore, token);
        if (!store.ok()) {
          return store.error();
        }
#if defined(BTE_ENABLE_TEST_HOOKS)
        waitAtCancellationBoundary(token);
        if (pauseNextMutation.exchange(false)) {
          mutationPaused.store(true);
          while (!releaseMutation.load() && !token.isCancellationRequested()) {
            std::this_thread::yield();
          }
          if (failMutation.exchange(false)) {
            return core::makeError(core::ErrorCode::internal,
                                   "Injected mutation failure");
          }
        }
#endif
        if (token.isCancellationRequested()) {
          return core::makeError(core::ErrorCode::cancelled,
                                 "Result removal was cancelled");
        }
        return store.value()->moveToTrash(resultId);
      },
      std::move(callback));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

std::uint64_t ResultLibraryRequests::requestRestore(std::string resultId,
                                                    ActionCallback callback) {
  return impl_->request<ActionResult>(
      this,
      [resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       resultId = std::move(resultId)](
          const core::CancellationToken &token) -> ActionResult {
        auto store = results::ResultStore::open(resultStore, dataStore, token);
        if (!store.ok()) {
          return store.error();
        }
#if defined(BTE_ENABLE_TEST_HOOKS)
        waitAtCancellationBoundary(token);
#endif
        if (token.isCancellationRequested()) {
          return core::makeError(core::ErrorCode::cancelled,
                                 "Result restore was cancelled");
        }
        return store.value()->restore(resultId);
      },
      std::move(callback));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

std::uint64_t ResultLibraryRequests::requestRename(std::string resultId,
                                                   std::string displayName,
                                                   ActionCallback callback) {
  return impl_->request<ActionResult>(
      this,
      [resultStore = impl_->resultStore, dataStore = impl_->dataStore,
       resultId = std::move(resultId), displayName = std::move(displayName)](
          const core::CancellationToken &token) -> ActionResult {
        auto store = results::ResultStore::open(resultStore, dataStore, token);
        if (!store.ok()) {
          return store.error();
        }
#if defined(BTE_ENABLE_TEST_HOOKS)
        waitAtCancellationBoundary(token);
#endif
        if (token.isCancellationRequested()) {
          return core::makeError(core::ErrorCode::cancelled,
                                 "Result rename was cancelled");
        }
        return store.value()->renameResult(resultId, displayName);
      },
      std::move(callback));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

void ResultLibraryRequests::cancel() noexcept {
  impl_->cancellation.requestCancellation();
  ++impl_->generation;
}

} // namespace bte::bindings

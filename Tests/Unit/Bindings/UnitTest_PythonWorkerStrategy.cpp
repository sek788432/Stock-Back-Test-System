#include "../Support/ScopedTemporaryDirectory.h"
#include "ManagedWorkerProcessTestHooks.h"
#include "PythonWorkerStrategy.h"
#include "RuntimeProfile.h"

#include <Bte/Core/CanonicalJson.h>
#include <Bte/Core/Digest.h>
#include <Bte/Core/Time.h>
#include <Bte/Data/ReleaseSnapshot.h>
#include <Bte/Engine/Backtest.h>
#include <Bte/Results/ResultStore.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <limits>
#include <memory>
#include <ranges>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#if defined(BTE_TEST_PYTHON_RESULT_REPLAY)
#include <Bte/Bindings/ResultReplay.h>
#include <QTemporaryDir>
#endif

namespace {

using bte::bindings::python::PythonWorkerStrategy;
using bte::strategy::StrategyCommandKind;

const std::string validStrategySource = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"

class Example:
    max_history_bars = 1
    indicators = {}

    def on_start(self, ctx):
        ctx.log.info("started", symbol=ctx.symbol)

    def on_market(self, ctx):
        ctx.log.info("market", close=ctx.bar.close)
        if ctx.timestamp_utc_ms == 1700000000000:
            ctx.orders.buy_market(ctx.symbol, quantity=2)

    def on_fill(self, fill, ctx):
        ctx.log.info("fill", side=fill["side"], quantity=fill["quantity_shares"])

    def on_finish(self, ctx):
        ctx.log.info("finished", position=ctx.portfolio.positions.get(ctx.symbol) is not None)

def create_strategy(params):
    assert params.get("fast_period") == 2
    assert params.get("slow_period") == 3
    assert params.get("quantity") == 2
    return Example()
)python";

const std::string parameterBoundaryStrategySource = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"

class Example:
    max_history_bars = 1
    indicators = {}

    def on_market(self, ctx):
        return None

def create_strategy(params):
    return Example()
)python";

bte::strategy::StrategyContext context(const std::int64_t timestamp,
                                       const std::int64_t position = 0) {
  using bte::core::Bar;
  using bte::core::Timestamp;
  return {.symbol = "AAPL",
          .bar = Bar{.ts = Timestamp{std::chrono::milliseconds{timestamp}},
                     .open = 10.0,
                     .high = 11.0,
                     .low = 9.0,
                     .close = 10.5,
                     .volume = 123.0},
          .cashMicrodollars = 12'345'678,
          .equityMicrodollars = 13'456'789,
          .positionShares = position,
          .markPriceNanodollars = 10'500'000'000};
}

nlohmann::json parameters() {
  return nlohmann::json{
      {"fast_period", 2}, {"slow_period", 3}, {"quantity", 2}};
}

struct TemporaryWorkerDirectory final {
  explicit TemporaryWorkerDirectory(const std::string_view name)
      : directory_("bte-python-worker-" + std::string{name}),
        path(directory_.path()) {}

  TemporaryWorkerDirectory(const TemporaryWorkerDirectory &) = delete;
  TemporaryWorkerDirectory &
  operator=(const TemporaryWorkerDirectory &) = delete;

  bte::test_support::ScopedTemporaryDirectory directory_;
  std::filesystem::path path;
};

std::string hexEncode(const std::string_view bytes) {
  static constexpr std::string_view digits = "0123456789abcdef";
  std::string result;
  result.reserve(bytes.size() * 2U);
  for (const auto character : bytes) {
    const auto byte = static_cast<unsigned char>(character);
    result.push_back(digits[byte >> 4U]);
    result.push_back(digits[byte & 0x0fU]);
  }
  return result;
}

std::filesystem::path
writeScriptedWorkerBootstrap(const std::filesystem::path &directory,
                             const std::string_view responseStage,
                             const std::string_view responseType,
                             const nlohmann::json &responsePayload) {
  const auto bootstrapPath = directory / "worker.py";
  const nlohmann::json configuration{
      {"responsePayload", responsePayload},
      {"responseStage", responseStage},
      {"responseType", responseType},
  };
  std::ofstream file{bootstrapPath};
  file << R"python(
import hashlib
import json
import os
import struct
import sys
import time

run_id = next(argument.split("=", 1)[1] for argument in sys.argv
              if argument.startswith("--run-id="))
sequence = 0
)python";
  file << "configuration = json.loads(bytes.fromhex(\""
       << hexEncode(configuration.dump()) << "\").decode(\"utf-8\"))\n";
  file << R"python(
def read_exact(descriptor, size):
    result = bytearray()
    while len(result) < size:
        chunk = os.read(descriptor, size - len(result))
        if not chunk:
            raise EOFError("protocol input closed")
        result.extend(chunk)
    return bytes(result)

def receive():
    size = struct.unpack(">I", read_exact(0, 4))[0]
    read_exact(0, 32)
    return json.loads(read_exact(0, size))

def send(message_type, payload):
    global sequence
    envelope = {
        "messageType": message_type,
        "payload": payload,
        "protocolVersion": 1,
        "runId": run_id,
        "sequence": sequence,
    }
    content = json.dumps(envelope, ensure_ascii=False, sort_keys=True,
                         separators=(",", ":")).encode("utf-8")
    frame = struct.pack(">I", len(content)) + hashlib.sha256(content).digest() + content
    offset = 0
    while offset < len(frame):
        offset += os.write(3, frame[offset:])
    sequence += 1

def send_test_response(stage):
    if configuration["responseStage"] == stage:
        if configuration["responseType"] == "exit":
            sys.exit(0)
        if configuration["responseType"] == "stall":
            send("shutdown-complete", configuration["responsePayload"])
            time.sleep(5)
        else:
            send(configuration["responseType"], configuration["responsePayload"])
        sys.exit(0)

python_version = ".".join(str(part) for part in sys.version_info[:3])
send_test_response("bootstrap")
send("bootstrap-ready", {"protocolVersion": 1, "pythonVersion": python_version})
receive()
send_test_response("handshake")
send("handshake-complete", {
    "pythonVersion": python_version,
    "stockbtApiVersion": "1",
})
receive()
send_test_response("module")
send("module-loaded", {"stockbtApiVersion": "1"})
receive()
send_test_response("factory")
send("strategy-loaded", {"indicators": [], "maxHistoryBars": 1})

while True:
    request = receive()
    if request["messageType"] == "history-seed":
        send_test_response("history-seed")
        send("history-seeded", {})
    elif request["messageType"] == "callback":
        send_test_response("callback")
        send_test_response("callback-" + request["payload"].get("hook", ""))
        send("callback-result", {
            "commands": [],
            "logs": [],
            "omittedLogBytes": 0,
            "omittedLogEntries": 0,
        })
    elif request["messageType"] == "shutdown":
        send_test_response("shutdown")
        send("shutdown-complete", {})
        break
)python";
  return bootstrapPath;
}

#if defined(BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH)
TEST(PythonWorkerStrategyTest,
     loadsTheProjectOwnedStockbtFromTheManagedProfile) {
  const auto runtime = bte::bindings::python::verifyRuntimeProfile(
      BTE_TEST_MANAGED_RUNTIME_PROFILE_PATH);
  ASSERT_TRUE(runtime.ok()) << runtime.error().message;
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {"fast": stockbt.SMA("fast", period=1)}
    def on_market(self, ctx):
        return

def create_strategy(params):
    return Example()
)python";

  bte::core::CancellationSource preRequestedCancellation;
  preRequestedCancellation.requestCancellation();
  const auto canceledBeforeRuntimeVerification = PythonWorkerStrategy::create(
      runtime.value(), BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source, parameters(),
      true, preRequestedCancellation.token());
  ASSERT_FALSE(canceledBeforeRuntimeVerification.ok());
  EXPECT_EQ(canceledBeforeRuntimeVerification.error().code,
            bte::core::ErrorCode::cancelled);

  const auto strategy = PythonWorkerStrategy::create(
      runtime.value(), BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source, parameters(),
      true);

  ASSERT_TRUE(strategy.ok()) << strategy.error().message;
  EXPECT_NE(strategy.value(), nullptr);

  TemporaryWorkerDirectory temporaryDirectory{"runtime-version-mismatch"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "bootstrap", "bootstrap-ready",
      nlohmann::json{{"protocolVersion", 1}, {"pythonVersion", "3.14.8"}});
  const auto mismatchedRuntime = PythonWorkerStrategy::create(
      runtime.value(), bootstrapPath, source, parameters(), true);
  ASSERT_FALSE(mismatchedRuntime.ok());
  EXPECT_EQ(mismatchedRuntime.error().code,
            bte::core::ErrorCode::runtimeIntegrityFailure);

  auto alteredRuntimeIdentity = runtime.value();
  alteredRuntimeIdentity.stockbtApiVersion = "2";
  const auto changedIdentity = PythonWorkerStrategy::create(
      alteredRuntimeIdentity, bootstrapPath, source, parameters(), true);
  ASSERT_FALSE(changedIdentity.ok());
  EXPECT_EQ(changedIdentity.error().code,
            bte::core::ErrorCode::runtimeIntegrityFailure);

  auto missingRuntime = runtime.value();
  missingRuntime.root = temporaryDirectory.path / "missing-profile";
  const auto missingProfile = PythonWorkerStrategy::create(
      missingRuntime, bootstrapPath, source, parameters(), true);
  ASSERT_FALSE(missingProfile.ok());
  EXPECT_EQ(missingProfile.error().code,
            bte::core::ErrorCode::runtimeIntegrityFailure);
}
#endif

#if defined(__unix__) || defined(__APPLE__)
TEST(PythonWorkerStrategyTest, runsLifecycleThroughTypedStrategySeam) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto strategy = std::move(strategyResult).value();

  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  const auto started = strategy->onStart(startContext);
  ASSERT_TRUE(started.ok()) << started.error().message;

  const auto market = strategy->onMarket(context(1'700'000'000'000LL));
  ASSERT_TRUE(market.ok()) << market.error().message;
  ASSERT_EQ(market.value().size(), 1U);
  EXPECT_EQ(market.value().front().kind, StrategyCommandKind::buyMarket);
  EXPECT_EQ(market.value().front().symbol, "AAPL");
  EXPECT_EQ(market.value().front().quantityShares, 2);

  const bte::strategy::StrategyFill fill{
      .timestamp =
          std::chrono::sys_time<std::chrono::milliseconds>{
              std::chrono::milliseconds{1'700'000'000'000LL}},
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 2,
      .priceNanodollars = 10'500'000'000,
      .amountMicrodollars = 21'000'000};
  ASSERT_TRUE(strategy->onFill(fill, context(1'700'000'000'000LL, 2)).ok());
  ASSERT_TRUE(strategy->onFinish(context(1'700'000'003'600'000LL, 2)).ok());

  const auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.get());
  ASSERT_NE(pythonStrategy, nullptr);
  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_GE(diagnostics.structuredLogs.size(), 4U);
  EXPECT_EQ(diagnostics.structuredLogs.front().at("message"), "started");
  EXPECT_EQ(diagnostics.streams.standardError.bytesSeen, 0U);
}

TEST(PythonWorkerStrategyTest, cancellationInterruptsModuleStartup) {
  bte::core::CancellationSource cancellation;
  auto creation = std::async(std::launch::async, [&cancellation] {
    return PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        "while True:\n    pass\n", parameters(), true, true,
        cancellation.token());
  });
  EXPECT_EQ(creation.wait_for(std::chrono::milliseconds{500}),
            std::future_status::timeout);
  cancellation.requestCancellation();
  ASSERT_EQ(creation.wait_for(std::chrono::seconds{3}),
            std::future_status::ready)
      << "canceling module startup must terminate the worker promptly";
  auto result = creation.get();
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::cancelled);
}

TEST(PythonWorkerStrategyTest,
     rejectsStartupWhenCancellationWasRequestedBeforeWorkerCreation) {
  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), true, true, cancellation.token());

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::cancelled);
  EXPECT_EQ(strategy.error().message, "Python Strategy startup was cancelled.");
}

TEST(PythonWorkerStrategyTest, cancellationInterruptsStrategyFactoryStartup) {
  bte::core::CancellationSource cancellation;
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"

def create_strategy(params):
    while True:
        pass
)python";
  auto creation = std::async(std::launch::async, [&cancellation, &source] {
    return PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true, true, cancellation.token());
  });
  EXPECT_EQ(creation.wait_for(std::chrono::milliseconds{500}),
            std::future_status::timeout);
  cancellation.requestCancellation();
  ASSERT_EQ(creation.wait_for(std::chrono::seconds{3}),
            std::future_status::ready)
      << "canceling strategy factory startup must terminate the worker "
         "promptly";
  auto result = creation.get();
  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::cancelled);
}

TEST(PythonWorkerStrategyTest, usesOnlyTheConfiguredTimezoneDatabasePath) {
  bte::test_support::ScopedTemporaryDirectory temporaryDirectory{
      "bte-python-timezone-test"};
  const auto timezonePath = temporaryDirectory.path();

  const std::string source = R"python(
import zoneinfo
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class TimezoneProbe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.log.info("timezone-path", paths=list(zoneinfo.TZPATH))
def create_strategy(params):
    return TimezoneProbe()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true, true, {}, {}, timezonePath);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto strategy = std::move(strategyResult).value();
  const auto result = strategy->onMarket(context(1'700'000'000'000LL));
  ASSERT_TRUE(result.ok()) << result.error().message;
  const auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.get());
  ASSERT_NE(pythonStrategy, nullptr);
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 1U);
  EXPECT_EQ(diagnostics.structuredLogs.front()
                .at("fields")
                .at("paths")
                .get<std::vector<std::string>>(),
            std::vector<std::string>{timezonePath.string()});
}

TEST(PythonWorkerStrategyTest, requiresConsentBeforeWorkerCreation) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), false);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::strategyConsentRequired);
}

TEST(PythonWorkerStrategyTest,
     rejectsMissingInterpreterAndBootstrapBeforeStartingWorker) {
  bte::test_support::ScopedTemporaryDirectory temporaryDirectory{
      "bte-missing-python-runtime"};
  const auto missingExecutable =
      temporaryDirectory.path() / "missing-python-executable";
  const auto missingBootstrap =
      temporaryDirectory.path() / "missing-python-bootstrap.py";
  ASSERT_FALSE(std::filesystem::exists(missingExecutable));
  ASSERT_FALSE(std::filesystem::exists(missingBootstrap));
  const auto startCountBefore =
      bte::bindings::python::testing::managedWorkerProcessStartCount();

  const auto missingRuntime = PythonWorkerStrategy::createForTesting(
      missingExecutable, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, validStrategySource,
      parameters(), true);
  ASSERT_FALSE(missingRuntime.ok());
  EXPECT_EQ(missingRuntime.error().code,
            bte::core::ErrorCode::runtimeUnavailable);

  const auto missingWorker = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, missingBootstrap, validStrategySource,
      parameters(), true);
  ASSERT_FALSE(missingWorker.ok());
  EXPECT_EQ(missingWorker.error().code,
            bte::core::ErrorCode::workerStartFailed);
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            startCountBefore);
}

TEST(PythonWorkerStrategyTest, rejectsMalformedSourceBeforeStartingAWorker) {
  struct InvalidSource final {
    std::string source;
    bte::core::ErrorCode expectedCode;
  };
  const auto startCountBefore =
      bte::bindings::python::testing::managedWorkerProcessStartCount();
  const std::array invalidSources{
      InvalidSource{{}, bte::core::ErrorCode::invalidArgument},
      InvalidSource{std::string{"source\0text", 11},
                    bte::core::ErrorCode::strategySourceContainsNul},
      InvalidSource{std::string{"\xef\xbb\xbf", 3},
                    bte::core::ErrorCode::invalidArgument},
      InvalidSource{std::string{"\xff", 1},
                    bte::core::ErrorCode::invalidStrategyEncoding},
      InvalidSource{
          std::string(bte::bindings::python::maximumWorkerSourceBytes + 1, 'x'),
          bte::core::ErrorCode::strategySourceTooLarge},
  };

  for (const auto &[source, expectedCode] : invalidSources) {
    const auto rejected = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.error().code, expectedCode);
    EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
              startCountBefore);
  }
}

TEST(PythonWorkerStrategyTest,
     normalizesBomAndBothCrLineEndingFormsBeforeModuleLoad) {
  std::string source{"\xef\xbb\xbf", 3};
  bool usedLoneCarriageReturn = false;
  for (const auto character : validStrategySource) {
    if (character != '\n') {
      source.push_back(character);
    } else if (!usedLoneCarriageReturn) {
      source.push_back('\r');
      usedLoneCarriageReturn = true;
    } else {
      source += "\r\n";
    }
  }
  const auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  const auto market =
      strategyResult.value()->onMarket(context(1'700'000'000'000LL));

  ASSERT_TRUE(market.ok()) << market.error().message;
  ASSERT_EQ(market.value().size(), 1U);
  EXPECT_EQ(market.value().front().kind, StrategyCommandKind::buyMarket);
}

TEST(PythonWorkerStrategyTest,
     rejectsMissingMarketBarsAndInvalidContextValues) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto missingBar = context(1'700'000'000'000LL);
  missingBar.bar.reset();
  const auto missingBarResult = strategyResult.value()->onMarket(missingBar);
  ASSERT_FALSE(missingBarResult.ok());
  EXPECT_EQ(missingBarResult.error().code,
            bte::core::ErrorCode::strategyContractViolation);

  auto emptySymbol = context(1'700'000'000'000LL);
  emptySymbol.symbol = {};
  const std::string invalidUtf8SymbolBytes{"\xff", 1};
  auto invalidUtf8Context = context(1'700'000'000'000LL);
  invalidUtf8Context.symbol = invalidUtf8SymbolBytes;
  const auto invalidContexts = std::array{
      context(1'700'000'000'000LL, -1),
      context(1'700'000'000'000LL,
              bte::strategy::maximumStrategyQuantityShares + 1),
      emptySymbol,
      invalidUtf8Context,
  };
  auto invalidMarkPrice = context(1'700'000'000'000LL);
  invalidMarkPrice.markPriceNanodollars = 0;
  for (auto invalidContext : invalidContexts) {
    const auto freshStrategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(freshStrategy.ok()) << freshStrategy.error().message;
    const auto result = freshStrategy.value()->onMarket(invalidContext);
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyContractViolation);
  }
  const auto freshStrategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(freshStrategy.ok()) << freshStrategy.error().message;
  const auto invalidMark = freshStrategy.value()->onMarket(invalidMarkPrice);
  ASSERT_FALSE(invalidMark.ok());
  EXPECT_EQ(invalidMark.error().code,
            bte::core::ErrorCode::strategyContractViolation);

  auto nonFiniteBar = context(1'700'000'000'000LL);
  nonFiniteBar.bar->close = std::numeric_limits<double>::infinity();
  const auto nonFiniteBarStrategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(nonFiniteBarStrategy.ok())
      << nonFiniteBarStrategy.error().message;
  const auto nonFiniteBarResult =
      nonFiniteBarStrategy.value()->onMarket(nonFiniteBar);
  ASSERT_FALSE(nonFiniteBarResult.ok());
  EXPECT_EQ(nonFiniteBarResult.error().code,
            bte::core::ErrorCode::strategyProtocolViolation);
}

TEST(PythonWorkerStrategyTest,
     rejectsInvalidContextBeforeOnFillAndOnFinishCallbacks) {
  const std::string invalidUtf8Symbol{"\xff", 1};
  auto invalidContext = context(1'700'000'000'000LL);
  invalidContext.symbol = invalidUtf8Symbol;
  const auto validFill = bte::strategy::StrategyFill{
      .timestamp = context(1'700'000'000'000LL).bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};

  auto fillStrategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(fillStrategy.ok()) << fillStrategy.error().message;
  const auto fillResult =
      fillStrategy.value()->onFill(validFill, invalidContext);
  ASSERT_FALSE(fillResult.ok());
  EXPECT_EQ(fillResult.error().code,
            bte::core::ErrorCode::strategyContractViolation);

  auto finishStrategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(finishStrategy.ok()) << finishStrategy.error().message;
  const auto finishResult = finishStrategy.value()->onFinish(invalidContext);
  ASSERT_FALSE(finishResult.ok());
  EXPECT_EQ(finishResult.error().code,
            bte::core::ErrorCode::strategyContractViolation);
}

TEST(PythonWorkerStrategyTest,
     rejectsInvalidStartContextBeforeCallingTheWorker) {
  const std::string invalidUtf8Symbol{"\xff", 1};
  auto invalidContext = context(1'700'000'000'000LL);
  invalidContext.symbol = invalidUtf8Symbol;
  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;

  const auto started = strategy.value()->onStart(invalidContext);

  ASSERT_FALSE(started.ok());
  EXPECT_EQ(started.error().code,
            bte::core::ErrorCode::strategyContractViolation);
  const auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
  ASSERT_NE(pythonStrategy, nullptr);
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredErrors.size(), 1U);
  EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_start");
}

TEST(PythonWorkerStrategyTest,
     rejectsDuplicateInvalidOrNonFiniteEngineIndicators) {
  const std::array invalidNames{
      bte::strategy::StrategyIndicatorValue{.name = "fast-name",
                                            .value = std::nullopt},
      bte::strategy::StrategyIndicatorValue{.name = "", .value = std::nullopt},
      bte::strategy::StrategyIndicatorValue{.name = std::string(65, 'a'),
                                            .value = std::nullopt},
  };
  const std::array duplicateNames{bte::strategy::StrategyIndicatorValue{
                                      .name = "fast", .value = std::nullopt},
                                  bte::strategy::StrategyIndicatorValue{
                                      .name = "fast", .value = std::nullopt}};
  const std::array nonFiniteValues{bte::strategy::StrategyIndicatorValue{
      .name = "fast",
      .value = bte::indicators::IndicatorValue{
          .value = std::numeric_limits<double>::quiet_NaN()}}};
  auto invalidNameContext = context(1'700'000'000'000LL);
  invalidNameContext.indicatorValues = invalidNames;
  auto duplicateNameContext = context(1'700'000'000'000LL);
  duplicateNameContext.indicatorValues = duplicateNames;
  auto nonFiniteContext = context(1'700'000'000'000LL);
  nonFiniteContext.indicatorValues = nonFiniteValues;
  const std::array invalidContexts{invalidNameContext, duplicateNameContext,
                                   nonFiniteContext};

  for (const auto &invalidContext : invalidContexts) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

    const auto result = strategyResult.value()->onMarket(invalidContext);

    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyContractViolation);
  }
}

TEST(PythonWorkerStrategyTest, rejectsCommandsDuringStrategyStartup) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_start(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=1)
    def on_market(self, ctx):
        return None
def create_strategy(params):
    return Example()
)python";
  const auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  const auto started =
      strategyResult.value()->onStart({.symbol = "AAPL",
                                       .bar = std::nullopt,
                                       .cashMicrodollars = 100'000'000,
                                       .equityMicrodollars = 100'000'000,
                                       .positionShares = 0,
                                       .markPriceNanodollars = std::nullopt});

  ASSERT_FALSE(started.ok());
  EXPECT_EQ(started.error().code,
            bte::core::ErrorCode::strategyCommandRejected);
}

TEST(PythonWorkerStrategyTest,
     rejectsMarketCommandForgedInWorkerStartupResponse) {
  TemporaryWorkerDirectory temporaryDirectory{"startup-command-response"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "callback-result",
      nlohmann::json{
          {"commands", nlohmann::json::array({nlohmann::json{
                           {"kind", "buy_market"},
                           {"quantity_shares", 1},
                           {"symbol", "AAPL"},
                       }})},
          {"logs", nlohmann::json::array()},
          {"omittedLogBytes", 0},
          {"omittedLogEntries", 0},
      });
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;

  const auto started = strategy.value()->onStart(
      bte::strategy::StrategyContext{.symbol = "AAPL",
                                     .bar = std::nullopt,
                                     .cashMicrodollars = 100'000'000,
                                     .equityMicrodollars = 100'000'000,
                                     .positionShares = 0,
                                     .markPriceNanodollars = std::nullopt});

  ASSERT_FALSE(started.ok());
  EXPECT_EQ(started.error().code,
            bte::core::ErrorCode::strategyCommandRejected);
  EXPECT_NE(started.error().message.find("unsupported command batch"),
            std::string::npos);
  const auto diagnostics = strategy.value()->takeDiagnostics();
  ASSERT_EQ(diagnostics.records.size(), 1U);
  EXPECT_EQ(diagnostics.records.front().errorCode, "StrategyCommandRejected");
  EXPECT_EQ(diagnostics.records.front().hook, "on_start");
}

TEST(PythonWorkerStrategyTest,
     rejectsCommandsReturnedByWorkerFillAndFinishHooks) {
  const auto payload = nlohmann::json{
      {"commands", nlohmann::json::array({nlohmann::json{
                       {"kind", "buy_market"},
                       {"quantity_shares", 1},
                       {"symbol", "AAPL"},
                   }})},
      {"logs", nlohmann::json::array()},
      {"omittedLogBytes", 0},
      {"omittedLogEntries", 0},
  };
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  const auto fill = bte::strategy::StrategyFill{
      .timestamp = context(1'700'000'000'000LL).bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};

  for (const auto hook :
       {std::string_view{"on_fill"}, std::string_view{"on_finish"}}) {
    TemporaryWorkerDirectory temporaryDirectory{
        std::string{"invalid-command-"} + std::string{hook}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, std::string{"callback-"} + std::string{hook},
        "callback-result", payload);
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;
    ASSERT_TRUE(strategy.value()->onStart(startContext).ok());

    const auto called =
        hook == "on_fill"
            ? strategy.value()->onFill(fill, context(1'700'000'000'000LL))
            : strategy.value()->onFinish(context(1'700'000'003'600'000LL));

    ASSERT_FALSE(called.ok()) << hook;
    EXPECT_EQ(called.error().code,
              bte::core::ErrorCode::strategyCommandRejected);
    const auto diagnostics = strategy.value()->takeDiagnostics();
    ASSERT_EQ(diagnostics.records.size(), 1U) << hook;
    EXPECT_EQ(diagnostics.records.front().hook, hook);
    EXPECT_EQ(diagnostics.records.front().errorCode, "StrategyCommandRejected");
  }
}

TEST(PythonWorkerStrategyTest, rejectsWarmupHistoryAboveTheDeclaredBudget) {
  const auto firstContext = context(1'700'000'000'000LL);
  const auto secondContext = context(1'700'000'003'600'000LL);
  const std::array warmupHistory{firstContext.bar.value(),
                                 secondContext.bar.value()};
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt,
      .warmupHistory = warmupHistory};
  TemporaryWorkerDirectory temporaryDirectory{"warmup-history-budget"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "callback-result",
      nlohmann::json{{"commands", nlohmann::json::array()},
                     {"logs", nlohmann::json::array()},
                     {"omittedLogBytes", 0},
                     {"omittedLogEntries", 0}});
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const auto started = strategy.value()->onStart(startContext);

  ASSERT_FALSE(started.ok());
  EXPECT_EQ(started.error().code, bte::core::ErrorCode::invalidHistoryRequest);
  EXPECT_EQ(started.error().message,
            "Python Strategy warm-up history exceeds its declared budget.");
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredErrors.size(), 1U);
  EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "warmup");
  EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
            "InvalidHistoryRequest");
}

TEST(PythonWorkerStrategyTest,
     rejectsWarmupHistoryAboveTheGlobalLimitBeforeLaunchingAWorker) {
  std::vector<bte::core::Bar> warmupHistory;
  warmupHistory.reserve(10'001);
  for (std::int64_t index = 0; index < 10'001; ++index) {
    warmupHistory.push_back(context(1'700'000'000'000LL + index).bar.value());
  }
  const auto startCountBefore =
      bte::bindings::python::testing::managedWorkerProcessStartCount();

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      parameterBoundaryStrategySource, parameters(), true, true, {},
      warmupHistory);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::invalidArgument);
  EXPECT_EQ(strategy.error().message,
            "Python Strategy warm-up history exceeds 10000 bars.");
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            startCountBefore);
}

TEST(PythonWorkerStrategyTest,
     reportsHistorySeedRejectionAndWorkerErrorsThroughOnStart) {
  struct HistorySeedCase final {
    std::string_view name;
    std::string_view responseType;
    nlohmann::json payload;
    bte::core::ErrorCode expectedError;
    std::string_view expectedMessage;
  };
  const std::array cases{
      HistorySeedCase{"worker error", "worker-error",
                      nlohmann::json{{"errorCode", "HistoryUnavailable"},
                                     {"message", "fixture history rejection"}},
                      bte::core::ErrorCode::historyUnavailable,
                      "fixture history rejection"},
      HistorySeedCase{"runtime error", "worker-error",
                      nlohmann::json{{"errorCode", "strategyRuntimeError"},
                                     {"message", "fixture runtime rejection"}},
                      bte::core::ErrorCode::strategyRuntimeError,
                      "fixture runtime rejection"},
      HistorySeedCase{
          "history budget", "worker-error",
          nlohmann::json{{"errorCode", "HistoryBudgetExceeded"},
                         {"message", "fixture history budget rejection"}},
          bte::core::ErrorCode::historyBudgetExceeded,
          "fixture history budget rejection"},
      HistorySeedCase{
          "future data", "worker-error",
          nlohmann::json{{"errorCode", "FutureDataRequest"},
                         {"message", "fixture future data rejection"}},
          bte::core::ErrorCode::futureDataRequest,
          "fixture future data rejection"},
      HistorySeedCase{"unexpected response", "unexpected",
                      nlohmann::json::object(),
                      bte::core::ErrorCode::strategyProtocolViolation,
                      "Python worker rejected its history seed."},
  };
  const auto historyContext = context(1'700'000'000'000LL);
  const std::array warmupHistory{historyContext.bar.value()};
  auto startContext = historyContext;
  startContext.bar.reset();
  startContext.warmupHistory = warmupHistory;

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"history-seed-" +
                                                std::string{testCase.name}};
    const auto bootstrapPath =
        writeScriptedWorkerBootstrap(temporaryDirectory.path, "history-seed",
                                     testCase.responseType, testCase.payload);
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true, true, {},
        warmupHistory);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;

    const auto started = strategy.value()->onStart(startContext);

    ASSERT_FALSE(started.ok()) << testCase.name;
    EXPECT_EQ(started.error().code, testCase.expectedError) << testCase.name;
    EXPECT_EQ(started.error().message, testCase.expectedMessage)
        << testCase.name;
    const auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);
    const auto diagnostics = pythonStrategy->diagnostics();
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "warmup")
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest, preservesHookLogsWhenPythonHookRaises) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.log.warning("before failure", phase="decision")
        raise ValueError("deliberate failure")
def create_strategy(params):
    return Example()
)python";
  const auto processStartsBeforeRun =
      bte::bindings::python::testing::managedWorkerProcessStartCount();
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            processStartsBeforeRun + 1);
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const auto failed =
      strategyResult.value()->onMarket(context(1'700'000'000'000LL), {});
  ASSERT_FALSE(failed.ok());
  EXPECT_EQ(failed.error().code, bte::core::ErrorCode::strategyRuntimeError);
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 1U);
  EXPECT_EQ(diagnostics.structuredLogs.front().at("message"), "before failure");
  ASSERT_EQ(diagnostics.structuredErrors.size(), 1U);
  EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
            "strategyRuntimeError");
  EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_market");
  EXPECT_EQ(diagnostics.structuredErrors.front().at("sourceLine"), 9);
  EXPECT_NE(diagnostics.structuredErrors.front()
                .at("traceback")
                .get<std::string>()
                .find("File \"strategy.py\", line 9"),
            std::string::npos);
}

TEST(PythonWorkerStrategyTest, preservesWorkerFailuresForEachLifecycleHook) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_start(self, ctx):
        raise RuntimeError("intentional on_start failure")
    def on_market(self, ctx):
        return None
    def on_fill(self, fill, ctx):
        raise RuntimeError("intentional on_fill failure")
    def on_finish(self, ctx):
        raise RuntimeError("intentional on_finish failure")
def create_strategy(params):
    return Example()
)python";
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  const bte::strategy::StrategyFill fill{
      .timestamp = context(1'700'000'000'000LL).bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};
  using HookInvocation =
      std::pair<std::string_view, std::function<bte::core::Result<void>(
                                      bte::strategy::Strategy &)>>;
  const std::array<HookInvocation, 3> hooks{{
      {"on_start",
       [&startContext](bte::strategy::Strategy &strategy) {
         return strategy.onStart(startContext);
       }},
      {"on_fill",
       [&fill](bte::strategy::Strategy &strategy) {
         return strategy.onFill(fill, context(1'700'000'000'000LL));
       }},
      {"on_finish",
       [](bte::strategy::Strategy &strategy) {
         return strategy.onFinish(context(1'700'000'003'600'000LL));
       }},
  }};

  for (const auto &[hook, invoke] : hooks) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
    auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
    ASSERT_NE(pythonStrategy, nullptr);

    const auto result = invoke(*strategyResult.value());

    ASSERT_FALSE(result.ok()) << hook;
    EXPECT_EQ(result.error().code, bte::core::ErrorCode::strategyRuntimeError)
        << hook;
    const auto diagnostics = pythonStrategy->diagnostics();
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << hook;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), hook);
    EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
              "strategyRuntimeError");
  }
}

TEST(PythonWorkerStrategyTest,
     rejectsEngineCommandsFromStartFillAndFinishHooks) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_start(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=1)
    def on_market(self, ctx):
        return None
    def on_fill(self, fill, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=1)
    def on_finish(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=1)
def create_strategy(params):
    return Example()
)python";
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  const bte::strategy::StrategyFill fill{
      .timestamp = context(1'700'000'000'000LL).bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};
  using HookInvocation =
      std::pair<std::string_view, std::function<bte::core::Result<void>(
                                      bte::strategy::Strategy &)>>;
  const std::array<HookInvocation, 3> hooks{{
      {"on_start",
       [&startContext](bte::strategy::Strategy &strategy) {
         return strategy.onStart(startContext);
       }},
      {"on_fill",
       [&fill](bte::strategy::Strategy &strategy) {
         return strategy.onFill(fill, context(1'700'000'000'000LL));
       }},
      {"on_finish",
       [](bte::strategy::Strategy &strategy) {
         return strategy.onFinish(context(1'700'000'003'600'000LL));
       }},
  }};

  for (const auto &[hook, invoke] : hooks) {
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;

    const auto result = invoke(*strategy.value());

    ASSERT_FALSE(result.ok()) << hook;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyCommandRejected)
        << hook;
    EXPECT_EQ(result.error().message, "orders are unavailable in this hook")
        << hook;
  }
}

TEST(PythonWorkerStrategyTest,
     marksCallbackDiagnosticsIncompleteWhenTheParentCancels) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.log.info("before cancellation")
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();
  const auto canceled = strategyResult.value()->onMarket(
      context(1'700'000'000'000LL), cancellation.token());

  ASSERT_FALSE(canceled.ok());
  EXPECT_EQ(canceled.error().code, bte::core::ErrorCode::cancelled);
  EXPECT_FALSE(pythonStrategy->diagnostics().complete);
}

TEST(PythonWorkerStrategyTest, preservesPrintedOutputOnStartupFailure) {
  for (const auto &source : {std::string{R"python(STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
print("module-output", flush=True)
raise RuntimeError("module failed")
def create_strategy(params):
    return None
)python"},
                             std::string{R"python(STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
def create_strategy(params):
    print("factory-output", flush=True)
    raise RuntimeError("factory failed")
)python"}}) {
    const auto result = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_FALSE(result.ok());
    EXPECT_NE(result.error().message.find("-output"), std::string::npos);
  }
}

TEST(PythonWorkerStrategyTest, reportsTruncatedStartupOutput) {
  const std::string source = R"python(STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
print("x" * 300000, flush=True)
raise RuntimeError("startup failed")
def create_strategy(params):
    return None
)python";
  const auto result = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_FALSE(result.ok());
  EXPECT_NE(result.error().message.find("output bytes omitted"),
            std::string::npos);
  EXPECT_LT(result.error().message.size(), 270000U);
}

TEST(PythonWorkerStrategyTest, capturesWorkerStdoutAsAnEngineDiagnostic) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        print("python-output")
        print("zz", end="")
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{
          .bars = {context(1'700'000'000'000LL).bar.value()},
          .symbol = "AAPL",
          .initialCapitalMicrodollars = 100'000'000,
          .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto pythonDiagnostics = pythonStrategy->diagnostics();
  ASSERT_NE(pythonDiagnostics.streams.standardOutput.retainedBytes.find(
                "python-output"),
            std::string::npos)
      << pythonDiagnostics.streams.standardOutput.bytesSeen;
  const auto &records = execution.value()->result().canonicalRecords;
  const auto output = std::ranges::find_if(records, [](const auto &record) {
    return record.family == bte::results::RecordFamily::log &&
           record.text.find("cHl0aG9uLW91dHB1dAp6eg==") != std::string::npos;
  });
  ASSERT_NE(output, records.end());
  EXPECT_NE(output->text.find(R"("hook":"worker")"), std::string::npos);
  EXPECT_NE(output->text.find("cHl0aG9uLW91dHB1dAp6eg=="), std::string::npos);
}

TEST(PythonWorkerStrategyTest, collectsWorkerStdoutOnceAfterGracefulShutdown) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        print("worker-stdout")
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const auto market =
      strategyResult.value()->onMarket(context(1'700'000'000'000LL));
  ASSERT_TRUE(market.ok()) << market.error().message;
  const auto finished =
      strategyResult.value()->onFinish(context(1'700'000'003'600'000LL));
  ASSERT_TRUE(finished.ok()) << finished.error().message;

  const auto diagnostics = strategyResult.value()->takeDiagnostics();
  ASSERT_EQ(diagnostics.records.size(), 1U);
  EXPECT_TRUE(diagnostics.complete);
  EXPECT_EQ(diagnostics.records.front().message, "stdout");
  EXPECT_NE(diagnostics.records.front().canonicalFieldsJson.find(
                "d29ya2VyLXN0ZG91dAo="),
            std::string::npos);
  EXPECT_NE(diagnostics.records.front().canonicalFieldsJson.find(
                R"("bytesSeen":"14")"),
            std::string::npos);
  EXPECT_TRUE(strategyResult.value()->takeDiagnostics().records.empty());
}

TEST(PythonWorkerStrategyTest,
     marksWorkerStreamIncompleteWhenStdoutExceedsRetentionLimit) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        print("x" * 300000)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{
          .bars = {context(1'700'000'000'000LL).bar.value()},
          .symbol = "AAPL",
          .initialCapitalMicrodollars = 100'000'000,
          .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_EQ(diagnostics.streams.standardOutput.bytesSeen, 300'001U);
  EXPECT_GT(diagnostics.streams.standardOutput.omittedBytes, 0U);
  EXPECT_FALSE(execution.value()->result().diagnosticsComplete);
  EXPECT_TRUE(std::ranges::any_of(
      execution.value()->result().canonicalRecords, [](const auto &record) {
        return record.family == bte::results::RecordFamily::log &&
               record.text.find(R"("hook":"worker")") != std::string::npos &&
               record.text.find("stdout") != std::string::npos &&
               record.text.find(R"("omittedBytes":")") != std::string::npos;
      }));
}

TEST(PythonWorkerStrategyTest,
     boundsRetainedStructuredLogBytesAcrossCallbacks) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        message = "x" * 1024
        for _ in range(100):
            ctx.log.info(message)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  std::vector<bte::core::Bar> bars;
  bars.reserve(11);
  for (std::int64_t index = 0; index < 11; ++index) {
    bars.push_back(context(1'700'000'000'000LL + index * 60'000).bar.value());
  }
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{.bars = std::move(bars),
                                   .symbol = "AAPL",
                                   .initialCapitalMicrodollars = 100'000'000,
                                   .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_FALSE(diagnostics.complete);
  EXPECT_FALSE(execution.value()->result().diagnosticsComplete);
  EXPECT_GT(diagnostics.omittedLogEntries, 0U);
  EXPECT_GT(diagnostics.omittedLogBytes, 0U);
  EXPECT_LT(diagnostics.structuredLogs.size(), 10'000U);
  EXPECT_EQ(std::ranges::count_if(diagnostics.structuredLogs,
                                  [](const auto &entry) {
                                    return entry.at("message") ==
                                           "DiagnosticsTruncated";
                                  }),
            1);
}

TEST(PythonWorkerStrategyTest,
     snapshotsStructuredLogFieldsBeforeTheStrategyCanMutateThem) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        fields = {"value": "small"}
        ctx.log.info("snapshot", payload=fields)
        fields["value"] = "x" * (1024 * 1024 + 1)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto strategy = std::move(strategyResult).value();

  const auto result = strategy->onMarket(context(1'700'000'000'000LL));

  ASSERT_TRUE(result.ok()) << result.error().message;
  const auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.get());
  ASSERT_NE(pythonStrategy, nullptr);
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 1U);
  EXPECT_EQ(
      diagnostics.structuredLogs.front().at("fields").at("payload").at("value"),
      "small");
}

TEST(PythonWorkerStrategyTest,
     doesNotAppendTruncationNoticeWhenStructuredLogEntryBudgetIsFull) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        for _ in range(100):
            ctx.log.info("x")
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  std::vector<bte::core::Bar> bars;
  bars.reserve(101);
  for (std::int64_t index = 0; index < 101; ++index) {
    bars.push_back(context(1'700'000'000'000LL + index * 60'000).bar.value());
  }
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{.bars = std::move(bars),
                                   .symbol = "AAPL",
                                   .initialCapitalMicrodollars = 100'000'000,
                                   .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_EQ(diagnostics.structuredLogs.size(), 10'000U);
  EXPECT_FALSE(diagnostics.complete);
  EXPECT_GT(diagnostics.omittedLogEntries, 0U);
  EXPECT_EQ(std::ranges::count_if(diagnostics.structuredLogs,
                                  [](const auto &entry) {
                                    return entry.at("message") ==
                                           "DiagnosticsTruncated";
                                  }),
            0);
}

TEST(PythonWorkerStrategyTest,
     reportsOmittedBytesForOversizedStartupSyntaxTraceback) {
  const std::string source = "STOCKBT_API_VERSION = \"1\"\n"
                             "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
                             "def broken(" +
                             std::string(60'000, ' ') + "x = )\n";
  const auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::strategySyntaxError);
  EXPECT_NE(strategyResult.error().message.find("traceback bytes omitted"),
            std::string::npos)
      << strategyResult.error().message;
  EXPECT_LE(strategyResult.error().message.size(), 64U * 1024U);
}

TEST(PythonWorkerStrategyTest,
     preservesRuntimeIntegrityFailureFromWorkerStartup) {
#if defined(__unix__) || defined(__APPLE__)
  bte::test_support::ScopedTemporaryDirectory temporaryDirectory{
      "bte-worker-error-mapping"};
  const auto bootstrapPath = temporaryDirectory.path() / "worker.py";
  const std::string bootstrap = R"python(
import hashlib
import json
import os
import struct
import sys

run_id = next(argument.split("=", 1)[1] for argument in sys.argv
              if argument.startswith("--run-id="))
sequence = 0

def read_exact(descriptor, size):
    result = bytearray()
    while len(result) < size:
        chunk = os.read(descriptor, size - len(result))
        if not chunk:
            raise EOFError("protocol input closed")
        result.extend(chunk)
    return bytes(result)

def receive():
    size = struct.unpack(">I", read_exact(0, 4))[0]
    read_exact(0, 32)
    return json.loads(read_exact(0, size))

def send(message_type, payload):
    global sequence
    envelope = {
        "messageType": message_type,
        "payload": payload,
        "protocolVersion": 1,
        "runId": run_id,
        "sequence": sequence,
    }
    content = json.dumps(envelope, ensure_ascii=False, sort_keys=True,
                         separators=(",", ":")).encode("utf-8")
    frame = struct.pack(">I", len(content)) + hashlib.sha256(content).digest() + content
    offset = 0
    while offset < len(frame):
        offset += os.write(3, frame[offset:])
    sequence += 1

python_version = ".".join(str(part) for part in sys.version_info[:3])
send("bootstrap-ready", {"protocolVersion": 1, "pythonVersion": python_version})
receive()
send("handshake-complete", {
    "pythonVersion": python_version,
    "stockbtApiVersion": "1",
})
receive()
send("module-loaded", {"stockbtApiVersion": "1"})
receive()
send("worker-error", {
    "errorCode": "RuntimeIntegrityFailure",
    "message": "managed runtime integrity check failed",
})
)python";
  {
    std::ofstream file{bootstrapPath};
    ASSERT_TRUE(file.good());
    file << bootstrap;
    ASSERT_TRUE(file.good());
  }

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath, validStrategySource,
      parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code,
            bte::core::ErrorCode::runtimeIntegrityFailure);
  EXPECT_EQ(strategy.error().message, "managed runtime integrity check failed");
#else
  GTEST_SKIP()
      << "POSIX worker process support is unavailable on this platform.";
#endif
}

TEST(PythonWorkerStrategyTest, mapsWorkerErrorDuringProtocolHandshake) {
  TemporaryWorkerDirectory temporaryDirectory{"handshake-error"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "handshake", "worker-error",
      nlohmann::json{{"errorCode", "WorkerHandshakeFailed"},
                     {"message", "fixture handshake rejection"}});

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::workerHandshakeFailed);
  EXPECT_EQ(strategy.error().message, "fixture handshake rejection");
}

TEST(PythonWorkerStrategyTest, rejectsMalformedProtocolHandshakeResponse) {
  TemporaryWorkerDirectory temporaryDirectory{"malformed-handshake"};
  const auto bootstrapPath =
      writeScriptedWorkerBootstrap(temporaryDirectory.path, "handshake",
                                   "unexpected", nlohmann::json::object());

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::workerHandshakeFailed);
  EXPECT_EQ(strategy.error().message,
            "Python worker handshake response is invalid.");
}

TEST(PythonWorkerStrategyTest,
     workerExitDuringBootstrapAndHandshakeReturnsStartupErrors) {
  for (const auto stage :
       {std::string_view{"bootstrap"}, std::string_view{"handshake"}}) {
    TemporaryWorkerDirectory temporaryDirectory{"worker-exit-" +
                                                std::string{stage}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, stage, "exit", nlohmann::json::object());

    const auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);

    ASSERT_FALSE(strategy.ok()) << stage;
    EXPECT_FALSE(strategy.error().message.empty()) << stage;
    EXPECT_NE(strategy.error().code, bte::core::ErrorCode::cancelled) << stage;
  }
}

TEST(PythonWorkerStrategyTest,
     workerExitDuringStartCallbackPreservesTransportFailure) {
  TemporaryWorkerDirectory temporaryDirectory{"worker-exit-on-start"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "exit", nlohmann::json::object());
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;

  const auto started = strategy.value()->onStart(
      bte::strategy::StrategyContext{.symbol = "AAPL",
                                     .bar = std::nullopt,
                                     .cashMicrodollars = 100'000'000,
                                     .equityMicrodollars = 100'000'000,
                                     .positionShares = 0,
                                     .markPriceNanodollars = std::nullopt});

  ASSERT_FALSE(started.ok());
  EXPECT_FALSE(started.error().message.empty());
  const auto diagnostics = strategy.value()->takeDiagnostics();
  EXPECT_FALSE(diagnostics.complete);
  ASSERT_EQ(diagnostics.records.size(), 1U);
  EXPECT_EQ(diagnostics.records.front().hook, "on_start");
}

TEST(PythonWorkerStrategyTest, rejectsMalformedStrategyContractFromWorker) {
  struct ContractCase final {
    std::string_view name;
    nlohmann::json payload;
    std::string_view expectedMessage;
  };
  const std::array cases{
      ContractCase{"invalid history budget",
                   nlohmann::json{{"indicators", nlohmann::json::array()},
                                  {"maxHistoryBars", 0}},
                   "Python worker returned an invalid strategy contract."},
      ContractCase{
          "unsupported indicator",
          nlohmann::json{
              {"indicators",
               nlohmann::json::array({nlohmann::json{
                   {"kind", "EMA"}, {"name", "fast"}, {"period", 1}}})},
              {"maxHistoryBars", 1}},
          "Python Strategy supports only valid SMA registrations."},
      ContractCase{
          "empty indicator name",
          nlohmann::json{{"indicators",
                          nlohmann::json::array({nlohmann::json{
                              {"kind", "SMA"}, {"name", ""}, {"period", 1}}})},
                         {"maxHistoryBars", 1}},
          "Python Strategy SMA names must be unique ASCII identifiers."},
      ContractCase{
          "overlong indicator name",
          nlohmann::json{{"indicators", nlohmann::json::array({nlohmann::json{
                                            {"kind", "SMA"},
                                            {"name", std::string(65, 'a')},
                                            {"period", 1}}})},
                         {"maxHistoryBars", 1}},
          "Python Strategy SMA names must be unique ASCII identifiers."},
      ContractCase{
          "duplicate indicator name",
          nlohmann::json{
              {"indicators",
               nlohmann::json::array(
                   {nlohmann::json{
                        {"kind", "SMA"}, {"name", "fast"}, {"period", 1}},
                    nlohmann::json{
                        {"kind", "SMA"}, {"name", "fast"}, {"period", 1}}})},
              {"maxHistoryBars", 1}},
          "Python Strategy SMA names must be unique ASCII identifiers."},
      ContractCase{
          "indicator period exceeds history budget",
          nlohmann::json{
              {"indicators",
               nlohmann::json::array({nlohmann::json{
                   {"kind", "SMA"}, {"name", "fast"}, {"period", 2}}})},
              {"maxHistoryBars", 1}},
          "Python Strategy history budget is smaller than an SMA period."},
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"strategy-contract-" +
                                                std::string{testCase.name}};
    const auto bootstrapPath =
        writeScriptedWorkerBootstrap(temporaryDirectory.path, "factory",
                                     "strategy-loaded", testCase.payload);

    const auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);

    ASSERT_FALSE(strategy.ok()) << testCase.name;
    EXPECT_EQ(strategy.error().code,
              bte::core::ErrorCode::strategyContractViolation)
        << testCase.name;
    EXPECT_EQ(strategy.error().message, testCase.expectedMessage)
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest, rejectsUnexpectedWorkerModuleResponse) {
  TemporaryWorkerDirectory temporaryDirectory{"unexpected-module-response"};
  const auto bootstrapPath =
      writeScriptedWorkerBootstrap(temporaryDirectory.path, "module",
                                   "unexpected", nlohmann::json::object());

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::strategyLoadFailed);
  EXPECT_EQ(strategy.error().message,
            "Python worker did not confirm module loading.");
}

TEST(PythonWorkerStrategyTest,
     reportsWorkerShutdownProtocolAndWorkerErrorsThroughOnFinish) {
  struct ShutdownCase final {
    std::string_view name;
    std::string_view responseType;
    nlohmann::json payload;
    bte::core::ErrorCode expectedError;
    std::string_view expectedMessage;
  };
  const std::array cases{
      ShutdownCase{"unexpected response", "unexpected",
                   nlohmann::json::object(),
                   bte::core::ErrorCode::strategyProtocolViolation,
                   "Python worker returned an invalid shutdown response."},
      ShutdownCase{"worker error", "worker-error",
                   nlohmann::json{{"errorCode", "WorkerHandshakeFailed"},
                                  {"message", "fixture shutdown rejection"}},
                   bte::core::ErrorCode::workerHandshakeFailed,
                   "fixture shutdown rejection"},
      ShutdownCase{"worker does not exit", "stall", nlohmann::json::object(),
                   bte::core::ErrorCode::workerHandshakeTimeout,
                   "Python worker did not complete its bounded shutdown."},
  };
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"shutdown-" +
                                                std::string{testCase.name}};
    const auto bootstrapPath =
        writeScriptedWorkerBootstrap(temporaryDirectory.path, "shutdown",
                                     testCase.responseType, testCase.payload);
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;
    auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);
    ASSERT_TRUE(strategy.value()->onStart(startContext).ok());

    const auto finished =
        strategy.value()->onFinish(context(1'700'000'003'600'000LL));

    ASSERT_FALSE(finished.ok()) << testCase.name;
    EXPECT_EQ(finished.error().code, testCase.expectedError) << testCase.name;
    EXPECT_EQ(finished.error().message, testCase.expectedMessage)
        << testCase.name;
    const auto diagnostics = pythonStrategy->diagnostics();
    EXPECT_FALSE(diagnostics.complete) << testCase.name;
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_finish")
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest, rejectsInvalidBootstrapIdentityFromWorker) {
  TemporaryWorkerDirectory temporaryDirectory{"bootstrap-identity"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "bootstrap", "bootstrap-ready",
      nlohmann::json{{"protocolVersion", 2}, {"pythonVersion", "3.14.9"}});

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::workerStartFailed);
  EXPECT_NE(strategy.error().message.find("bootstrap identity is invalid"),
            std::string::npos);
}

TEST(PythonWorkerStrategyTest, mapsWorkerErrorDuringModuleLoad) {
  TemporaryWorkerDirectory temporaryDirectory{"module-load-error"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "module", "worker-error",
      nlohmann::json{{"errorCode", "StrategySyntaxError"},
                     {"message", "fixture syntax failure"}});

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::strategySyntaxError);
  EXPECT_EQ(strategy.error().message,
            "StrategySyntaxError: fixture syntax failure");
}

TEST(PythonWorkerStrategyTest,
     preservesKnownWorkerErrorCodesAcrossStartupBoundaries) {
  struct ErrorMappingCase final {
    std::string_view workerCode;
    bte::core::ErrorCode expectedCode;
  };
  const std::array cases{
      ErrorMappingCase{"InvalidStrategyEncoding",
                       bte::core::ErrorCode::invalidStrategyEncoding},
      ErrorMappingCase{"StrategySourceTooLarge",
                       bte::core::ErrorCode::strategySourceTooLarge},
      ErrorMappingCase{"InvalidStrategyParameters",
                       bte::core::ErrorCode::invalidStrategyParameters},
      ErrorMappingCase{"StrategyConsentRequired",
                       bte::core::ErrorCode::strategyConsentRequired},
      ErrorMappingCase{"StrategyCommandRejected",
                       bte::core::ErrorCode::strategyCommandRejected},
      ErrorMappingCase{"StrategyContractViolation",
                       bte::core::ErrorCode::strategyContractViolation},
      ErrorMappingCase{"StrategyLoadFailed",
                       bte::core::ErrorCode::strategyLoadFailed},
      ErrorMappingCase{"StrategySyntaxError",
                       bte::core::ErrorCode::strategySyntaxError},
      ErrorMappingCase{"StrategyImportNotAllowed",
                       bte::core::ErrorCode::strategyImportNotAllowed},
      ErrorMappingCase{"StrategySourceContainsNul",
                       bte::core::ErrorCode::strategySourceContainsNul},
      ErrorMappingCase{"UnsupportedStrategyApiVersion",
                       bte::core::ErrorCode::unsupportedStrategyApiVersion},
      ErrorMappingCase{"StrategyFactoryFailed",
                       bte::core::ErrorCode::strategyFactoryFailed},
      ErrorMappingCase{"RuntimeUnavailable",
                       bte::core::ErrorCode::runtimeUnavailable},
      ErrorMappingCase{"RuntimeIntegrityFailure",
                       bte::core::ErrorCode::runtimeIntegrityFailure},
      ErrorMappingCase{"strategyRuntimeError",
                       bte::core::ErrorCode::strategyRuntimeError},
      ErrorMappingCase{"StrategyProtocolViolation",
                       bte::core::ErrorCode::strategyProtocolViolation},
      ErrorMappingCase{"WorkerHandshakeFailed",
                       bte::core::ErrorCode::workerHandshakeFailed},
      ErrorMappingCase{"InvalidHistoryRequest",
                       bte::core::ErrorCode::invalidHistoryRequest},
      ErrorMappingCase{"HistoryUnavailable",
                       bte::core::ErrorCode::historyUnavailable},
      ErrorMappingCase{"HistoryBudgetExceeded",
                       bte::core::ErrorCode::historyBudgetExceeded},
      ErrorMappingCase{"FutureDataRequest",
                       bte::core::ErrorCode::futureDataRequest},
      ErrorMappingCase{"UnknownWorkerErrorCode",
                       bte::core::ErrorCode::strategyProtocolViolation},
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{
        "startup-error-" + std::string{testCase.workerCode}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "factory", "worker-error",
        nlohmann::json{{"errorCode", testCase.workerCode},
                       {"message", "fixture startup failure"}});

    const auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);

    ASSERT_FALSE(strategy.ok()) << testCase.workerCode;
    EXPECT_EQ(strategy.error().code, testCase.expectedCode)
        << testCase.workerCode;
    EXPECT_FALSE(strategy.error().message.empty()) << testCase.workerCode;
  }
}

TEST(PythonWorkerStrategyTest, appendsValidatedFactoryErrorSourceDiagnostics) {
  TemporaryWorkerDirectory temporaryDirectory{"factory-valid-diagnostics"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "factory", "worker-error",
      nlohmann::json{
          {"diagnostics",
           nlohmann::json{{"omittedTracebackBytes", 5},
                          {"sourceColumn", 4},
                          {"sourceLine", 12},
                          {"traceback", "Traceback: factory failed"}}},
          {"errorCode", "StrategyFactoryFailed"},
          {"message", "fixture factory failure"}});

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code, bte::core::ErrorCode::strategyFactoryFailed);
  EXPECT_EQ(strategy.error().message,
            "fixture factory failure\nAt strategy.py:12:4\n"
            "Traceback: factory failed\n... 5 traceback bytes omitted");

  TemporaryWorkerDirectory noLocationDirectory{"factory-no-location"};
  const auto noLocationBootstrap = writeScriptedWorkerBootstrap(
      noLocationDirectory.path, "factory", "worker-error",
      nlohmann::json{
          {"diagnostics", nlohmann::json{{"omittedTracebackBytes", 0},
                                         {"sourceColumn", nullptr},
                                         {"sourceLine", nullptr},
                                         {"traceback", ""}}},
          {"errorCode", "StrategyFactoryFailed"},
          {"message", "factory failed without location"}});
  const auto noLocation = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, noLocationBootstrap,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(noLocation.ok());
  EXPECT_EQ(noLocation.error().code,
            bte::core::ErrorCode::strategyFactoryFailed);
  EXPECT_EQ(noLocation.error().message, "factory failed without location");
}

TEST(PythonWorkerStrategyTest, rejectsInvalidFactoryErrorDiagnosticValues) {
  struct InvalidDiagnosticsCase final {
    std::string_view name;
    nlohmann::json diagnostics;
    std::string_view expectedMessage;
  };
  const std::array cases{
      InvalidDiagnosticsCase{"negative-omitted-bytes",
                             nlohmann::json{{"omittedTracebackBytes", -1},
                                            {"sourceColumn", nullptr},
                                            {"sourceLine", nullptr},
                                            {"traceback", ""}},
                             "malformed startup diagnostics"},
      InvalidDiagnosticsCase{"zero-source-line",
                             nlohmann::json{{"omittedTracebackBytes", 0},
                                            {"sourceColumn", 1},
                                            {"sourceLine", 0},
                                            {"traceback", "Traceback"}},
                             "invalid startup source location"},
      InvalidDiagnosticsCase{"boolean-source-column",
                             nlohmann::json{{"omittedTracebackBytes", 0},
                                            {"sourceColumn", true},
                                            {"sourceLine", 1},
                                            {"traceback", "Traceback"}},
                             "invalid startup source location"},
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"factory-invalid-diagnostics-" +
                                                std::string{testCase.name}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "factory", "worker-error",
        nlohmann::json{{"diagnostics", testCase.diagnostics},
                       {"errorCode", "StrategyFactoryFailed"},
                       {"message", "fixture factory failure"}});

    const auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);

    ASSERT_FALSE(strategy.ok()) << testCase.name;
    EXPECT_EQ(strategy.error().code,
              bte::core::ErrorCode::strategyProtocolViolation)
        << testCase.name;
    EXPECT_NE(strategy.error().message.find(testCase.expectedMessage),
              std::string::npos)
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest, rejectsMalformedFactoryStartupDiagnostics) {
  TemporaryWorkerDirectory temporaryDirectory{"factory-diagnostics"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "factory", "worker-error",
      nlohmann::json{{"diagnostics", nlohmann::json::object()},
                     {"errorCode", "StrategyFactoryFailed"},
                     {"message", "fixture factory failure"}});

  const auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);

  ASSERT_FALSE(strategy.ok());
  EXPECT_EQ(strategy.error().code,
            bte::core::ErrorCode::strategyProtocolViolation);
  EXPECT_NE(strategy.error().message.find("malformed startup diagnostics"),
            std::string::npos);
}

TEST(PythonWorkerStrategyTest,
     rejectsMalformedCallbackLogsAndOmissionCountsFromWorker) {
  struct MalformedDiagnosticsCase final {
    std::string_view name;
    nlohmann::json logs;
    nlohmann::json omittedLogBytes;
    nlohmann::json omittedLogEntries;
    bte::core::ErrorCode expectedError;
  };
  const std::array cases{
      MalformedDiagnosticsCase{
          .name = "logs-not-array",
          .logs = "not-an-array",
          .omittedLogBytes = 0,
          .omittedLogEntries = 0,
          .expectedError = bte::core::ErrorCode::strategyProtocolViolation,
      },
      MalformedDiagnosticsCase{
          .name = "log-entry-missing-message",
          .logs = nlohmann::json::array({nlohmann::json{
              {"fields", nlohmann::json::object()}, {"level", "info"}}}),
          .omittedLogBytes = 0,
          .omittedLogEntries = 0,
          .expectedError = bte::core::ErrorCode::strategyProtocolViolation,
      },
      MalformedDiagnosticsCase{
          .name = "invalid-log-level",
          .logs = nlohmann::json::array(
              {nlohmann::json{{"fields", nlohmann::json::object()},
                              {"level", "trace"},
                              {"message", "bad level"}}}),
          .omittedLogBytes = 0,
          .omittedLogEntries = 0,
          .expectedError = bte::core::ErrorCode::strategyContractViolation,
      },
      MalformedDiagnosticsCase{
          .name = "negative-omitted-entry-count",
          .logs = nlohmann::json::array(),
          .omittedLogBytes = 0,
          .omittedLogEntries = -1,
          .expectedError = bte::core::ErrorCode::strategyProtocolViolation,
      },
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{testCase.name};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "callback", "callback-result",
        nlohmann::json{{"commands", nlohmann::json::array()},
                       {"logs", testCase.logs},
                       {"omittedLogBytes", testCase.omittedLogBytes},
                       {"omittedLogEntries", testCase.omittedLogEntries}});
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;
    auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);

    const auto result =
        strategy.value()->onMarket(context(1'700'000'000'000LL), {});

    ASSERT_FALSE(result.ok()) << testCase.name;
    EXPECT_EQ(result.error().code, testCase.expectedError) << testCase.name;
    const auto diagnostics = pythonStrategy->diagnostics();
    EXPECT_FALSE(diagnostics.complete) << testCase.name;
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_market")
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest, rejectsInvalidCommandsReturnedByWorker) {
  struct InvalidCommandCase final {
    std::string_view name;
    nlohmann::json commands;
    std::string_view expectedMessage;
  };
  const auto validBuy = nlohmann::json{
      {"kind", "buy_market"}, {"quantity_shares", 1}, {"symbol", "AAPL"}};
  const std::array cases{
      InvalidCommandCase{"commands-not-array", nlohmann::json::object(),
                         "unsupported command batch"},
      InvalidCommandCase{"too-many-commands",
                         nlohmann::json::array({validBuy, validBuy}),
                         "unsupported command batch"},
      InvalidCommandCase{"missing-command-field",
                         nlohmann::json::array({nlohmann::json{
                             {"quantity_shares", 1}, {"symbol", "AAPL"}}}),
                         "malformed command"},
      InvalidCommandCase{
          "boolean-quantity",
          nlohmann::json::array({nlohmann::json{{"kind", "buy_market"},
                                                {"quantity_shares", true},
                                                {"symbol", "AAPL"}}}),
          "malformed command"},
      InvalidCommandCase{
          "wrong-symbol",
          nlohmann::json::array({nlohmann::json{{"kind", "buy_market"},
                                                {"quantity_shares", 1},
                                                {"symbol", "MSFT"}}}),
          "symbol does not match"},
      InvalidCommandCase{"oversized-quantity",
                         nlohmann::json::array({nlohmann::json{
                             {"kind", "buy_market"},
                             {"quantity_shares",
                              bte::strategy::maximumStrategyQuantityShares + 1},
                             {"symbol", "AAPL"}}}),
                         "quantity is invalid"},
      InvalidCommandCase{
          "unknown-kind",
          nlohmann::json::array({nlohmann::json{{"kind", "sell_market"},
                                                {"quantity_shares", 1},
                                                {"symbol", "AAPL"}}}),
          "kind or quantity is invalid"},
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{testCase.name};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "callback", "callback-result",
        nlohmann::json{{"commands", testCase.commands},
                       {"logs", nlohmann::json::array()},
                       {"omittedLogBytes", 0},
                       {"omittedLogEntries", 0}});
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;
    auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);

    const auto result =
        strategy.value()->onMarket(context(1'700'000'000'000LL), {});

    ASSERT_FALSE(result.ok()) << testCase.name;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyCommandRejected)
        << testCase.name;
    EXPECT_NE(result.error().message.find(testCase.expectedMessage),
              std::string::npos)
        << testCase.name << ": " << result.error().message;
    const auto diagnostics = pythonStrategy->diagnostics();
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
              "StrategyCommandRejected")
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest,
     retainsCallbackFailureWithoutWorkerDiagnosticEnvelope) {
  TemporaryWorkerDirectory temporaryDirectory{"callback-error"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "worker-error",
      nlohmann::json{{"errorCode", "strategyRuntimeError"},
                     {"message", "fixture callback failure"}});
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const auto result =
      strategy.value()->onMarket(context(1'700'000'000'000LL), {});

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::strategyRuntimeError);
  EXPECT_EQ(result.error().message, "fixture callback failure");
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredErrors.size(), 1U);
  EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_market");
  EXPECT_EQ(diagnostics.structuredErrors.front().at("message"),
            "fixture callback failure");
  EXPECT_TRUE(diagnostics.complete);
}

TEST(PythonWorkerStrategyTest,
     rejectsMalformedSuccessfulResponsesForEveryLifecycleHook) {
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  const bte::strategy::StrategyFill fill{
      .timestamp = context(1'700'000'000'000LL).bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};
  using HookInvocation =
      std::pair<std::string_view, std::function<bte::core::Result<void>(
                                      bte::strategy::Strategy &)>>;
  const std::array<HookInvocation, 4> hooks{{
      {"on_start",
       [&startContext](bte::strategy::Strategy &strategy) {
         return strategy.onStart(startContext);
       }},
      {"on_market",
       [](bte::strategy::Strategy &strategy) {
         const auto result = strategy.onMarket(context(1'700'000'000'000LL));
         return result.ok() ? bte::core::Result<void>{}
                            : bte::core::Result<void>{result.error()};
       }},
      {"on_fill",
       [&fill](bte::strategy::Strategy &strategy) {
         return strategy.onFill(fill, context(1'700'000'000'000LL));
       }},
      {"on_finish",
       [](bte::strategy::Strategy &strategy) {
         return strategy.onFinish(context(1'700'000'003'600'000LL));
       }},
  }};

  for (const auto &[hook, invoke] : hooks) {
    TemporaryWorkerDirectory temporaryDirectory{"malformed-callback-" +
                                                std::string{hook}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "callback", "callback-result",
        nlohmann::json::object());
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;
    auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);

    const auto result = invoke(*strategy.value());

    ASSERT_FALSE(result.ok()) << hook;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyProtocolViolation)
        << hook;
    EXPECT_EQ(result.error().message,
              "Python worker returned a malformed callback response.")
        << hook;
    const auto diagnostics = pythonStrategy->diagnostics();
    EXPECT_FALSE(diagnostics.complete) << hook;
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << hook;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), hook);
  }
}

TEST(PythonWorkerStrategyTest, rejectsMalformedWorkerCallbackErrorDiagnostics) {
  TemporaryWorkerDirectory temporaryDirectory{"callback-error-diagnostics"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "worker-error",
      nlohmann::json{{"diagnostics", nlohmann::json{{"hook", "on_fill"}}},
                     {"errorCode", "strategyRuntimeError"},
                     {"message", "fixture callback failure"}});
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const auto result =
      strategy.value()->onMarket(context(1'700'000'000'000LL), {});

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code,
            bte::core::ErrorCode::strategyProtocolViolation);
  EXPECT_NE(result.error().message.find("malformed hook diagnostics"),
            std::string::npos);
  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_FALSE(diagnostics.complete);
  ASSERT_EQ(diagnostics.structuredErrors.size(), 1U);
  EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
            "StrategyProtocolViolation");
}

TEST(PythonWorkerStrategyTest,
     rejectsMalformedWorkerErrorDiagnosticsFromFillAndFinishHooks) {
  const auto marketContext = context(1'700'000'000'000LL);
  auto finishContext = marketContext;
  finishContext.bar.reset();
  finishContext.markPriceNanodollars.reset();
  const bte::strategy::StrategyFill fill{
      .timestamp = marketContext.bar->ts,
      .side = bte::strategy::StrategyFillSide::buy,
      .quantityShares = 1,
      .priceNanodollars = 1'000'000'000,
      .amountMicrodollars = 1'000'000};
  using HookInvocation =
      std::pair<std::string_view, std::function<bte::core::Result<void>(
                                      bte::strategy::Strategy &)>>;
  const std::array<HookInvocation, 3> hooks{{
      {"on_start",
       [](bte::strategy::Strategy &strategy) {
         return strategy.onStart(bte::strategy::StrategyContext{
             .symbol = "AAPL",
             .bar = std::nullopt,
             .cashMicrodollars = 100'000'000,
             .equityMicrodollars = 100'000'000,
             .positionShares = 0,
             .markPriceNanodollars = std::nullopt});
       }},
      {"on_fill",
       [&fill, &marketContext](bte::strategy::Strategy &strategy) {
         return strategy.onFill(fill, marketContext);
       }},
      {"on_finish",
       [&finishContext](bte::strategy::Strategy &strategy) {
         return strategy.onFinish(finishContext);
       }},
  }};

  for (const auto &[hook, invoke] : hooks) {
    TemporaryWorkerDirectory temporaryDirectory{"callback-error-" +
                                                std::string{hook}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "callback", "worker-error",
        nlohmann::json{
            {"diagnostics", nlohmann::json{{"hook", std::string{hook}}}},
            {"errorCode", "strategyRuntimeError"},
            {"message", "fixture callback failure"}});
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;

    const auto result = invoke(*strategy.value());

    ASSERT_FALSE(result.ok()) << hook;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyProtocolViolation)
        << hook;
    EXPECT_NE(result.error().message.find("malformed hook diagnostics"),
              std::string::npos)
        << hook;
    const auto diagnostics = strategy.value()->takeDiagnostics();
    EXPECT_FALSE(diagnostics.complete) << hook;
    ASSERT_EQ(diagnostics.records.size(), 1U) << hook;
    EXPECT_EQ(diagnostics.records.front().kind,
              bte::strategy::StrategyDiagnosticKind::terminal)
        << hook;
    EXPECT_EQ(diagnostics.records.front().hook, hook);
    EXPECT_EQ(diagnostics.records.front().errorCode,
              "StrategyProtocolViolation");
  }
}

TEST(PythonWorkerStrategyTest, rejectsInvalidWorkerHookCountsLocationsAndLogs) {
  const nlohmann::json validDiagnostics{
      {"hook", "on_market"},        {"logs", nlohmann::json::array()},
      {"omittedLogBytes", 0},       {"omittedLogEntries", 0},
      {"omittedTracebackBytes", 0}, {"sourceColumn", nullptr},
      {"sourceLine", nullptr},      {"traceback", ""},
  };
  auto booleanCount = validDiagnostics;
  booleanCount["omittedLogBytes"] = true;
  auto negativeCount = validDiagnostics;
  negativeCount["omittedTracebackBytes"] = -1;
  auto invalidLocation = validDiagnostics;
  invalidLocation["sourceLine"] = true;
  auto overflowingLocation = validDiagnostics;
  overflowingLocation["sourceColumn"] =
      static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max()) + 1;
  auto malformedLogs = validDiagnostics;
  malformedLogs["logs"] =
      nlohmann::json::array({nlohmann::json{{"fields", "not an object"},
                                            {"level", "info"},
                                            {"message", "fixture log"}}});
  const std::array cases{
      std::pair{"boolean omission count", booleanCount},
      std::pair{"negative traceback omission", negativeCount},
      std::pair{"boolean source location", invalidLocation},
      std::pair{"overflowing source column", overflowingLocation},
      std::pair{"malformed log entry", malformedLogs},
  };

  for (const auto &[name, diagnostics] : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"invalid-hook-diagnostics-" +
                                                std::string{name}};
    const auto bootstrapPath = writeScriptedWorkerBootstrap(
        temporaryDirectory.path, "callback", "worker-error",
        nlohmann::json{{"diagnostics", diagnostics},
                       {"errorCode", "strategyRuntimeError"},
                       {"message", "fixture callback failure"}});
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;

    const auto result =
        strategy.value()->onMarket(context(1'700'000'000'000LL));

    ASSERT_FALSE(result.ok()) << name;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyProtocolViolation)
        << name << ": " << result.error().message;
  }
}

TEST(PythonWorkerStrategyTest, rejectsMalformedSuccessfulCallbackDiagnostics) {
  struct CallbackDiagnosticsCase final {
    std::string_view name;
    nlohmann::json payload;
    std::string_view expectedMessage;
  };
  const std::array cases{
      CallbackDiagnosticsCase{
          "logs are not an array",
          nlohmann::json{{"commands", nlohmann::json::array()},
                         {"logs", "invalid"},
                         {"omittedLogBytes", 0},
                         {"omittedLogEntries", 0}},
          "Python worker returned malformed diagnostics."},
      CallbackDiagnosticsCase{
          "negative omission count",
          nlohmann::json{{"commands", nlohmann::json::array()},
                         {"logs", nlohmann::json::array()},
                         {"omittedLogBytes", -1},
                         {"omittedLogEntries", 0}},
          "Python worker returned invalid diagnostic counts."},
      CallbackDiagnosticsCase{
          "boolean omission count",
          nlohmann::json{{"commands", nlohmann::json::array()},
                         {"logs", nlohmann::json::array()},
                         {"omittedLogBytes", true},
                         {"omittedLogEntries", 0}},
          "Python worker returned invalid diagnostic counts."},
      CallbackDiagnosticsCase{
          "boolean omission entry count",
          nlohmann::json{{"commands", nlohmann::json::array()},
                         {"logs", nlohmann::json::array()},
                         {"omittedLogBytes", 0},
                         {"omittedLogEntries", true}},
          "Python worker returned invalid diagnostic counts."},
  };

  for (const auto &testCase : cases) {
    TemporaryWorkerDirectory temporaryDirectory{"callback-diagnostics-" +
                                                std::string{testCase.name}};
    const auto bootstrapPath =
        writeScriptedWorkerBootstrap(temporaryDirectory.path, "callback",
                                     "callback-result", testCase.payload);
    auto strategy = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
        parameterBoundaryStrategySource, parameters(), true);
    ASSERT_TRUE(strategy.ok()) << strategy.error().message;

    const auto result =
        strategy.value()->onMarket(context(1'700'000'000'000LL));

    ASSERT_FALSE(result.ok()) << testCase.name;
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyProtocolViolation)
        << testCase.name;
    EXPECT_EQ(result.error().message, testCase.expectedMessage)
        << testCase.name;
    const auto *pythonStrategy =
        dynamic_cast<PythonWorkerStrategy *>(strategy.value().get());
    ASSERT_NE(pythonStrategy, nullptr);
    const auto diagnostics = pythonStrategy->diagnostics();
    EXPECT_FALSE(diagnostics.complete) << testCase.name;
    ASSERT_EQ(diagnostics.structuredErrors.size(), 1U) << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("hook"), "on_market")
        << testCase.name;
    EXPECT_EQ(diagnostics.structuredErrors.front().at("errorCode"),
              "StrategyProtocolViolation")
        << testCase.name;
  }
}

TEST(PythonWorkerStrategyTest,
     rejectsOversizedWorkerErrorEnvelopeBeforeStoringDiagnostics) {
  TemporaryWorkerDirectory temporaryDirectory{"oversized-error-envelope"};
  const auto bootstrapPath = writeScriptedWorkerBootstrap(
      temporaryDirectory.path, "callback", "worker-error",
      nlohmann::json{{"errorCode", "strategyRuntimeError"},
                     {"message", std::string(64U * 1024U + 1U, 'x')}});
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, bootstrapPath,
      parameterBoundaryStrategySource, parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;

  const auto result = strategy.value()->onMarket(context(1'700'000'000'000LL));

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code,
            bte::core::ErrorCode::strategyProtocolViolation);
  EXPECT_EQ(result.error().message,
            "Python worker returned a malformed error envelope.");
  const auto diagnostics = strategy.value()->takeDiagnostics();
  EXPECT_FALSE(diagnostics.complete);
  ASSERT_EQ(diagnostics.records.size(), 1U);
  EXPECT_EQ(diagnostics.records.front().errorCode, "StrategyProtocolViolation");
}

TEST(PythonWorkerStrategyTest, marksResultIncompleteAfterBoundedLogTruncation) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        message = "x" * 8192
        for _ in range(100):
            ctx.log.info(message)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{
          .bars = {context(1'700'000'000'000LL).bar.value()},
          .symbol = "AAPL",
          .initialCapitalMicrodollars = 100'000'000,
          .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto &result = execution.value()->result();
  EXPECT_FALSE(result.diagnosticsComplete);
  EXPECT_EQ(std::ranges::count_if(
                result.canonicalRecords,
                [](const auto &record) {
                  return record.family == bte::results::RecordFamily::log &&
                         record.text.find("DiagnosticsTruncated") !=
                             std::string::npos;
                }),
            1);
  EXPECT_TRUE(
      std::ranges::any_of(result.canonicalRecords, [](const auto &record) {
        return record.family == bte::results::RecordFamily::log &&
               record.text.find(R"("hook":"on_market")") != std::string::npos;
      }));

  const auto diagnostics = pythonStrategy->diagnostics();
  EXPECT_GT(diagnostics.omittedLogEntries, 0U);
  EXPECT_GT(diagnostics.omittedLogBytes, 0U);
  EXPECT_EQ(std::ranges::count_if(diagnostics.structuredLogs,
                                  [](const auto &entry) {
                                    return entry.at("message") ==
                                           "DiagnosticsTruncated";
                                  }),
            1);
}

TEST(PythonWorkerStrategyTest,
     rejectsDeepAndOversizedStructuredLogFieldsAtomically) {
  const std::array invalidLogFields{
      std::string_view{R"python(detail={"a":{"b":{"c":{"d":{"e":1}}}}})python"},
      std::string_view{R"python(**{"x" * 257: 1})python"},
  };

  for (const auto logFields : invalidLogFields) {
    const std::string source = std::string{R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=1)
        ctx.log.info("invalid fields", )python"} +
                               std::string{logFields} + ")" + R"python(
def create_strategy(params):
    return Example()
)python";
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

    auto execution = bte::engine::BacktestExecution::start(
        bte::engine::BacktestRequest{
            .bars = {context(1'700'000'000'000LL).bar.value()},
            .symbol = "AAPL",
            .initialCapitalMicrodollars = 100'000'000,
            .quantityShares = 1,
        },
        std::move(strategyResult).value());
    ASSERT_TRUE(execution.ok()) << execution.error().message;

    const auto advanced = execution.value()->advance();

    ASSERT_FALSE(advanced.ok());
    EXPECT_EQ(advanced.error().code,
              bte::core::ErrorCode::strategyContractViolation);
    EXPECT_EQ(execution.value()->status(), bte::results::RunStatus::failed);
    EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
    EXPECT_TRUE(std::ranges::none_of(
        execution.value()->result().canonicalRecords, [](const auto &record) {
          return record.family == bte::results::RecordFamily::order ||
                 record.family == bte::results::RecordFamily::fill ||
                 record.family == bte::results::RecordFamily::portfolio;
        }));
  }
}

TEST(PythonWorkerStrategyTest, validatesFrozenParametersBeforeLaunchingWorker) {
  auto invalidParameters = parameters();
  invalidParameters["fast_period"] = 3;
  invalidParameters["slow_period"] = 3;

  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, invalidParameters, true);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::invalidStrategyParameters);
}

TEST(PythonWorkerStrategyTest, acceptsRunParameterLimitBoundaries) {
  const auto boundaryParameters = std::array{
      nlohmann::json{{"fast_period", 1}, {"slow_period", 2}, {"quantity", 1}},
      nlohmann::json{{"fast_period", 9999},
                     {"slow_period", 10000},
                     {"quantity", 1'000'000'000}},
  };

  for (const auto &configuration : boundaryParameters) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        parameterBoundaryStrategySource, configuration, true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  }
}

TEST(PythonWorkerStrategyTest,
     rejectsOutOfRangeRunParametersBeforeLaunchingWorker) {
  const auto invalidParameters = std::array{
      nlohmann::json{{"fast_period", 1}, {"slow_period", 2}},
      nlohmann::json{{"fast_period", 1},
                     {"slow_period", 2},
                     {"quantity", 1},
                     {"unexpected", 0}},
      nlohmann::json{{"fast_period", 0}, {"slow_period", 2}, {"quantity", 1}},
      nlohmann::json{
          {"fast_period", 10001}, {"slow_period", 10000}, {"quantity", 1}},
      nlohmann::json{{"fast_period", 1}, {"slow_period", 0}, {"quantity", 1}},
      nlohmann::json{
          {"fast_period", 1}, {"slow_period", 10001}, {"quantity", 1}},
      nlohmann::json{{"fast_period", 1}, {"slow_period", 2}, {"quantity", 0}},
      nlohmann::json{
          {"fast_period", 1}, {"slow_period", 2}, {"quantity", 1'000'000'001}},
      nlohmann::json{{"fast_period", 1}, {"slow_period", 2}, {"quantity", 1.5}},
      nlohmann::json{{"fast_period", 1.5}, {"slow_period", 2}, {"quantity", 1}},
      nlohmann::json{{"fast_period", 1},
                     {"slow_period", 2},
                     {"quantity", std::numeric_limits<std::uint64_t>::max()}},
      nlohmann::json{
          {"fast_period", true}, {"slow_period", 2}, {"quantity", 1}},
  };

  for (const auto &configuration : invalidParameters) {
    const auto startCountBefore =
        bte::bindings::python::testing::managedWorkerProcessStartCount();
    const auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        parameterBoundaryStrategySource, configuration, true);

    ASSERT_FALSE(strategyResult.ok());
    EXPECT_EQ(strategyResult.error().code,
              bte::core::ErrorCode::invalidStrategyParameters);
    EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
              startCountBefore);
  }
}

TEST(PythonWorkerStrategyTest, exposesOnlyValidatedSmaRequirements) {
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 3
    indicators = {
        "F1_1": stockbt.SMA("F1_1", period=2),
        "slow": stockbt.SMA("slow", period=3),
    }
    def on_market(self, ctx):
        return None
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  const auto &requirements = strategyResult.value()->requirements();
  EXPECT_EQ(requirements.maxHistoryBars, 3U);
  ASSERT_EQ(requirements.indicators.size(), 2U);
  EXPECT_EQ(requirements.indicators[0].name, "F1_1");
  EXPECT_EQ(requirements.indicators[0].definition.kind,
            bte::indicators::IndicatorKind::sma);
  EXPECT_EQ(requirements.indicators[0].definition.period, 2);
  EXPECT_EQ(requirements.indicators[1].name, "slow");
  EXPECT_EQ(requirements.indicators[1].definition.period, 3);
}

TEST(PythonWorkerStrategyTest,
     rejectsIndicatorPeriodAboveDeclaredHistoryBudget) {
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 2
    indicators = {"slow": stockbt.SMA("slow", period=3)}
    def on_market(self, ctx):
        return None
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::strategyContractViolation);
  EXPECT_NE(strategyResult.error().message.find("history budget"),
            std::string::npos);
}

TEST(PythonWorkerStrategyTest, rejectsUnregisteredIndicatorDefinitions) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 3
    indicators = {"fast": {"kind": "EMA", "name": "fast", "period": 2}}
    def on_market(self, ctx):
        return None
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::strategyContractViolation);
  EXPECT_NE(strategyResult.error().message.find("SMA"), std::string::npos);
}

TEST(PythonWorkerStrategyTest, hashRandomizationIsStableAcrossFreshWorkers) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class HashProbe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.log.info("hash", value=str(hash("same-functional-input")))
def create_strategy(params):
    return HashProbe()
)python";

  const auto run =
      [&]() -> bte::core::Result<std::vector<bte::results::CanonicalRecord>> {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    if (!strategyResult.ok()) {
      return strategyResult.error();
    }
    auto execution = bte::engine::BacktestExecution::start(
        {.bars = {{.ts = bte::core::Timestamp{std::chrono::milliseconds{
                       1'700'000'000'000}},
                   .open = 10.0,
                   .high = 11.0,
                   .low = 9.0,
                   .close = 10.0,
                   .volume = 100.0}},
         .symbol = "AAPL",
         .initialCapitalMicrodollars = 1'000'000'000,
         .quantityShares = 1},
        std::move(strategyResult).value());
    if (!execution.ok()) {
      return execution.error();
    }
    auto completed = execution.value()->runToCompletion();
    if (!completed.ok()) {
      return completed.error();
    }
    return execution.value()->result().canonicalRecords;
  };

  const auto first = run();
  ASSERT_TRUE(first.ok()) << first.error().message;
  const auto second = run();
  ASSERT_TRUE(second.ok()) << second.error().message;
  EXPECT_EQ(first.value(), second.value());
}

TEST(PythonWorkerStrategyTest, sampleSmaCrossMatchesIndependentEngineLedger) {
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class SmaCross:
    max_history_bars = 3
    indicators = {
        "fast": stockbt.SMA("fast", period=2),
        "slow": stockbt.SMA("slow", period=3),
    }
    def __init__(self):
        self.previous_fast = None
        self.previous_slow = None
    def on_market(self, ctx):
        fast = ctx.indicators.get("fast")
        slow = ctx.indicators.get("slow")
        ctx.log.info("sma", timestamp=ctx.timestamp_utc_ms, fast=fast, slow=slow)
        if fast is not None and slow is not None:
            crossed_up = (
                self.previous_fast is not None
                and self.previous_slow is not None
                and self.previous_fast <= self.previous_slow
                and fast > slow
            )
            crossed_down = (
                self.previous_fast is not None
                and self.previous_slow is not None
                and self.previous_fast >= self.previous_slow
                and fast < slow
            )
            position = ctx.portfolio.positions.get(ctx.symbol)
            is_long = position is not None and position.quantity_shares > 0
            if not is_long and crossed_up:
                ctx.orders.buy_market(ctx.symbol, quantity=1)
            elif is_long and crossed_down:
                ctx.orders.close_position(ctx.symbol)
        self.previous_fast = fast
        self.previous_slow = slow
def create_strategy(params):
    return SmaCross()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  using bte::core::Bar;
  using bte::core::Timestamp;
  const auto start = std::int64_t{1'700'000'000'000};
  const std::array closes{3.0, 2.0, 1.0, 2.0, 4.0, 1.0, 1.0, 1.0};
  const std::array opens{3.0, 2.0, 1.0, 2.0, 4.0, 5.0, 1.0, 2.0};
  std::vector<Bar> bars;
  bars.reserve(closes.size());
  for (std::size_t index = 0; index < closes.size(); ++index) {
    const auto hour = static_cast<std::int64_t>(index + (index >= 6 ? 1 : 0));
    const auto low = std::min({opens[index], closes[index], 1.0});
    const auto high = std::max({opens[index], closes[index], 5.0});
    bars.push_back(Bar{
        .ts = Timestamp{std::chrono::milliseconds{start + hour * 3'600'000}},
        .open = opens[index],
        .high = high,
        .low = low,
        .close = closes[index],
        .volume = 100.0,
    });
  }
  auto request = bte::engine::BacktestRequest{
      .bars = std::move(bars),
      .symbol = "AAPL",
      .initialCapitalMicrodollars = 100'000'000,
      .quantityShares = 1,
  };
  auto execution = bte::engine::BacktestExecution::start(
      std::move(request), std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto &result = execution.value()->result();
  EXPECT_EQ(result.status, bte::results::RunStatus::completed);
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 8U);
  const std::array<std::optional<double>, 8> expectedFast{
      std::nullopt, 2.5, 1.5, 1.5, 3.0, 2.5, 1.0, 1.0};
  const std::array<std::optional<double>, 8> expectedSlow{
      std::nullopt, std::nullopt, 2.0, 5.0 / 3.0,
      7.0 / 3.0,    7.0 / 3.0,    2.0, 1.0};
  for (std::size_t index = 0; index < diagnostics.structuredLogs.size();
       ++index) {
    const auto &log = diagnostics.structuredLogs[index];
    ASSERT_EQ(log.at("message"), "sma");
    const auto &fields = log.at("fields");
    EXPECT_EQ(fields.at("timestamp"),
              start + static_cast<std::int64_t>(index + (index >= 6 ? 1 : 0)) *
                          3'600'000);
    if (expectedFast[index].has_value()) {
      EXPECT_DOUBLE_EQ(fields.at("fast").get<double>(),
                       expectedFast[index].value());
    } else {
      EXPECT_TRUE(fields.at("fast").is_null());
    }
    if (expectedSlow[index].has_value()) {
      EXPECT_DOUBLE_EQ(fields.at("slow").get<double>(),
                       expectedSlow[index].value());
    } else {
      EXPECT_TRUE(fields.at("slow").is_null());
    }
  }
  ASSERT_EQ(result.fills.size(), 2U)
      << nlohmann::json{diagnostics.structuredLogs}.dump();
  EXPECT_EQ(result.fills[0].priceNanodollars, 5'000'500'000);
  EXPECT_EQ(result.fills[0].timestamp,
            Timestamp{std::chrono::milliseconds{start + 5 * 3'600'000}});
  EXPECT_EQ(result.fills[1].priceNanodollars, 1'999'800'000);
  EXPECT_EQ(result.fills[1].timestamp,
            Timestamp{std::chrono::milliseconds{start + 8 * 3'600'000}});
  EXPECT_EQ(result.cashMicrodollars, 96'999'300);
  EXPECT_EQ(result.equityMicrodollars, 96'999'300);
  EXPECT_EQ(result.pnlMicrodollars, -3'000'700);
  EXPECT_EQ(result.positionShares, 0);
  EXPECT_EQ(diagnostics.streams.standardError.bytesSeen, 0U);
}

TEST(PythonWorkerStrategyTest, expiredSmaOutlierCannotSuppressNextOpenOrder) {
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Strategy:
    max_history_bars = 2
    indicators = {"mean": stockbt.SMA("mean", period=2)}
    def __init__(self):
        self.step = 0
    def on_market(self, ctx):
        self.step += 1
        mean = ctx.indicators.get("mean")
        ctx.log.info("mean", value=mean)
        if self.step == 3 and mean > 0.75e-9:
            ctx.orders.buy_market(ctx.symbol, quantity=1)
def create_strategy(params):
    return Strategy()
)python";
  auto strategy = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategy.ok()) << strategy.error().message;
  const auto start = std::int64_t{1'700'000'000'000};
  std::vector<bte::core::Bar> bars;
  const std::array prices{1e9, 1e-9, 1e-9, 2.0};
  for (std::size_t index = 0; index < prices.size(); ++index) {
    bars.push_back(
        {.ts = bte::core::Timestamp{std::chrono::milliseconds{
             start + static_cast<std::int64_t>(index * index) * 3'600'000}},
         .open = prices[index],
         .high = prices[index],
         .low = prices[index],
         .close = prices[index],
         .volume = 100.0});
  }
  auto execution = bte::engine::BacktestExecution::start(
      {.bars = std::move(bars),
       .symbol = "AAPL",
       .initialCapitalMicrodollars = 1'000'000'000,
       .quantityShares = 1},
      std::move(strategy).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;
  const auto completed = execution.value()->runToCompletion();
  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto &result = execution.value()->result();
  ASSERT_EQ(result.fills.size(), 1U);
  EXPECT_EQ(result.fills.front().priceNanodollars, 2'000'200'000);
  EXPECT_EQ(
      result.fills.front().timestamp,
      bte::core::Timestamp{std::chrono::milliseconds{start + 9 * 3'600'000}});
  EXPECT_EQ(result.positionShares, 1);
  EXPECT_EQ(result.cashMicrodollars, 997'999'800);
  EXPECT_EQ(result.equityMicrodollars, 999'999'800);
  EXPECT_EQ(result.pnlMicrodollars, -200);
}

TEST(PythonWorkerStrategyTest, historyReturnsImmutableInclusiveActualBars) {
  const std::string source = R"python(
import stockbt
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class HistoryProbe:
    max_history_bars = 3
    indicators = {
        "fast": stockbt.SMA("fast", period=2),
        "slow": stockbt.SMA("slow", period=3),
    }
    def on_market(self, ctx):
        bars = ctx.history(ctx.symbol, count=3)
        prior = ctx.history(
            ctx.symbol, count=3, end_utc_ms=ctx.timestamp_utc_ms - 1
        )
        immutable = isinstance(bars, tuple)
        try:
            bars[-1].close = -1.0
            immutable = False
        except AttributeError:
            pass
        ctx.log.info(
            "history",
            timestamps=[bar.timestamp_utc_ms for bar in bars],
            closes=[bar.close for bar in bars],
            prior_timestamps=[bar.timestamp_utc_ms for bar in prior],
            fast=ctx.indicators["fast"],
            slow=ctx.indicators["slow"],
            immutable=immutable,
        )
def create_strategy(params):
    return HistoryProbe()
)python";
  using bte::core::Bar;
  using bte::core::Timestamp;
  const auto start = std::int64_t{1'700'100'000'000};
  const auto makeBar = [](const std::int64_t hour, const double close) {
    return Bar{
        .ts = Timestamp{std::chrono::milliseconds{start + hour * 3'600'000}},
        .open = close,
        .high = close,
        .low = close,
        .close = close,
        .volume = 10.0,
    };
  };
  std::vector<Bar> history{makeBar(-2, 10.0), makeBar(-1, 11.0)};
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true, true, {}, history);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  auto request = bte::engine::BacktestRequest{
      .bars = {makeBar(0, 12.0), makeBar(2, 13.0), makeBar(3, 14.0)},
      .historyBars = std::move(history),
      .symbol = "AAPL",
      .initialCapitalMicrodollars = 100'000'000,
      .quantityShares = 1,
  };
  auto execution = bte::engine::BacktestExecution::start(
      std::move(request), std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 3U);
  const std::array<std::vector<std::int64_t>, 3> expectedTimestamps{
      std::vector<std::int64_t>{start - 2 * 3'600'000, start - 3'600'000,
                                start},
      std::vector<std::int64_t>{start - 3'600'000, start,
                                start + 2 * 3'600'000},
      std::vector<std::int64_t>{start, start + 2 * 3'600'000,
                                start + 3 * 3'600'000}};
  const std::array<std::vector<double>, 3> expectedCloses{
      std::vector<double>{10.0, 11.0, 12.0},
      std::vector<double>{11.0, 12.0, 13.0},
      std::vector<double>{12.0, 13.0, 14.0}};
  const std::array expectedFast{11.5, 12.5, 13.5};
  const std::array expectedSlow{11.0, 12.0, 13.0};
  const std::array<std::vector<std::int64_t>, 3> expectedPriorTimestamps{
      std::vector<std::int64_t>{start - 2 * 3'600'000, start - 3'600'000},
      std::vector<std::int64_t>{start - 3'600'000, start},
      std::vector<std::int64_t>{start, start + 2 * 3'600'000}};
  for (std::size_t index = 0; index < diagnostics.structuredLogs.size();
       ++index) {
    const auto &log = diagnostics.structuredLogs[index];
    ASSERT_EQ(log.at("message"), "history");
    const auto &fields = log.at("fields");
    EXPECT_TRUE(fields.at("immutable").get<bool>());
    EXPECT_EQ(fields.at("timestamps").get<std::vector<std::int64_t>>(),
              expectedTimestamps[index]);
    EXPECT_EQ(fields.at("closes").get<std::vector<double>>(),
              expectedCloses[index]);
    EXPECT_DOUBLE_EQ(fields.at("fast").get<double>(), expectedFast[index]);
    EXPECT_DOUBLE_EQ(fields.at("slow").get<double>(), expectedSlow[index]);
    EXPECT_EQ(fields.at("prior_timestamps").get<std::vector<std::int64_t>>(),
              expectedPriorTimestamps[index]);
  }
}

TEST(PythonWorkerStrategyTest, historySeedAcceptsTheExactTenThousandBarLimit) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class HistoryBoundary:
    max_history_bars = 10000
    indicators = {}
    def on_market(self, ctx):
        bars = ctx.history(ctx.symbol, count=10000)
        ctx.log.info(
            "boundary",
            count=len(bars),
            first=bars[0].timestamp_utc_ms,
            last=bars[-1].timestamp_utc_ms,
        )
def create_strategy(params):
    return HistoryBoundary()
)python";
  using bte::core::Bar;
  using bte::core::Timestamp;
  const auto start = std::int64_t{1'700'500'000'000};
  std::vector<Bar> history;
  history.reserve(10'000);
  for (std::int64_t index = 0; index < 10'000; ++index) {
    const auto timestamp = start + index * 3'600'000;
    history.push_back(Bar{
        .ts = Timestamp{std::chrono::milliseconds{timestamp}},
        .open = 10.0,
        .high = 10.0,
        .low = 10.0,
        .close = 10.0,
        .volume = 100.0,
    });
  }
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true, true, {}, history);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  auto request = bte::engine::BacktestRequest{
      .bars = {Bar{.ts = Timestamp{std::chrono::milliseconds{
                       start + std::int64_t{10'000} * 3'600'000}},
                   .open = 10.0,
                   .high = 10.0,
                   .low = 10.0,
                   .close = 10.0,
                   .volume = 100.0}},
      .historyBars = std::move(history),
      .symbol = "AAPL",
      .initialCapitalMicrodollars = 100'000'000,
      .quantityShares = 1,
  };
  auto execution = bte::engine::BacktestExecution::start(
      std::move(request), std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto completed = execution.value()->runToCompletion();

  ASSERT_TRUE(completed.ok()) << completed.error().message;
  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 1U);
  const auto &fields = diagnostics.structuredLogs.front().at("fields");
  EXPECT_EQ(fields.at("count"), 10'000);
  EXPECT_EQ(fields.at("first"), start + 3'600'000);
  EXPECT_EQ(fields.at("last"), start + std::int64_t{10'000} * 3'600'000);
}

TEST(PythonWorkerStrategyTest,
     simplePythonThresholdMatchesSelectableEngineEvents) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Threshold:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        position = ctx.portfolio.positions.get(ctx.symbol)
        if ctx.bar.close > 1.5 and position is None:
            ctx.orders.buy_market(ctx.symbol, quantity=1)
def create_strategy(params):
    return Threshold()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  using bte::core::Bar;
  using bte::core::Timestamp;
  const auto start = std::int64_t{1'700'400'000'000};
  const std::vector<Bar> bars{
      {.ts = Timestamp{std::chrono::milliseconds{start}},
       .open = 1.0,
       .high = 1.0,
       .low = 1.0,
       .close = 1.0,
       .volume = 10.0},
      {.ts = Timestamp{std::chrono::milliseconds{start + 3'600'000}},
       .open = 2.0,
       .high = 2.0,
       .low = 2.0,
       .close = 2.0,
       .volume = 10.0},
      {.ts = Timestamp{std::chrono::milliseconds{start + 7'200'000}},
       .open = 1.0,
       .high = 1.0,
       .low = 1.0,
       .close = 1.0,
       .volume = 10.0},
  };
  const auto makeRequest =
      [&bars](std::optional<bte::strategy::SelectableStrategyPlan> selectable =
                  std::nullopt) {
        return bte::engine::BacktestRequest{
            .bars = bars,
            .symbol = "AAPL",
            .initialCapitalMicrodollars = 100'000'000,
            .quantityShares = 1,
            .selectableStrategy = std::move(selectable),
        };
      };
  bte::strategy::SelectableStrategyPlan plan{
      .buy = {.logic = bte::strategy::ConditionLogic::all,
              .conditions = {bte::strategy::Condition{
                  .source = bte::strategy::ConditionSource::barField,
                  .comparison = bte::strategy::Comparison::greaterThan,
                  .threshold = 1.5,
                  .thresholdDomain = bte::indicators::NumericDomain::price,
                  .barField = bte::indicators::BarField::close}}},
      .sell = {},
  };
  auto selectable = bte::engine::BacktestExecution::start(makeRequest(plan));
  ASSERT_TRUE(selectable.ok()) << selectable.error().message;
  auto python = bte::engine::BacktestExecution::start(
      makeRequest(), std::move(strategyResult).value());
  ASSERT_TRUE(python.ok()) << python.error().message;

  const auto selectableCompleted = selectable.value()->runToCompletion();
  const auto pythonCompleted = python.value()->runToCompletion();

  ASSERT_TRUE(selectableCompleted.ok()) << selectableCompleted.error().message;
  ASSERT_TRUE(pythonCompleted.ok()) << pythonCompleted.error().message;
  EXPECT_EQ(selectable.value()->result().canonicalRecords,
            python.value()->result().canonicalRecords);
  ASSERT_EQ(python.value()->result().fills.size(), 1U);
  EXPECT_EQ(python.value()->result().fills.front().timestamp,
            Timestamp{std::chrono::milliseconds{start + 7'200'000}});
  EXPECT_EQ(python.value()->result().fills.front().priceNanodollars,
            1'000'100'000);
}

TEST(PythonWorkerStrategyTest,
     historyRejectsInvalidFutureAndOverBudgetRequests) {
  const auto runFailure = [](const std::string &source,
                             const bte::core::ErrorCode expectedError) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    EXPECT_TRUE(strategyResult.ok()) << strategyResult.error().message;
    if (!strategyResult.ok()) {
      return;
    }
    using bte::core::Bar;
    using bte::core::Timestamp;
    auto request = bte::engine::BacktestRequest{
        .bars = {Bar{
            .ts = Timestamp{std::chrono::milliseconds{1'700'200'000'000}},
            .open = 10.0,
            .high = 10.0,
            .low = 10.0,
            .close = 10.0,
            .volume = 10.0}},
        .symbol = "AAPL",
        .initialCapitalMicrodollars = 100'000'000,
        .quantityShares = 1,
    };
    auto execution = bte::engine::BacktestExecution::start(
        std::move(request), std::move(strategyResult).value());
    ASSERT_TRUE(execution.ok()) << execution.error().message;

    const auto advanced = execution.value()->advance();

    ASSERT_FALSE(advanced.ok());
    EXPECT_EQ(advanced.error().code, expectedError);
    EXPECT_EQ(execution.value()->status(), bte::results::RunStatus::failed);
    EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
    EXPECT_TRUE(std::ranges::none_of(
        execution.value()->result().canonicalRecords, [](const auto &record) {
          return record.family == bte::results::RecordFamily::order ||
                 record.family == bte::results::RecordFamily::fill ||
                 record.family == bte::results::RecordFamily::portfolio;
        }));
  };

  runFailure(R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.history(ctx.symbol, count=1, end_utc_ms=ctx.timestamp_utc_ms + 1)
def create_strategy(params):
    return Probe()
)python",
             bte::core::ErrorCode::futureDataRequest);
  runFailure(R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.history(ctx.symbol, count=2)
def create_strategy(params):
    return Probe()
)python",
             bte::core::ErrorCode::historyBudgetExceeded);
  runFailure(R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.history(ctx.symbol, count=True)
def create_strategy(params):
    return Probe()
)python",
             bte::core::ErrorCode::invalidHistoryRequest);
  runFailure(R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.history("MSFT", count=1)
def create_strategy(params):
    return Probe()
)python",
             bte::core::ErrorCode::invalidHistoryRequest);
  runFailure(R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.history(ctx.symbol, count=1, end_utc_ms=True)
def create_strategy(params):
    return Probe()
)python",
             bte::core::ErrorCode::invalidHistoryRequest);
}

TEST(PythonWorkerStrategyTest, historyIsUnavailableBeforeAStartTimestamp) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Probe:
    max_history_bars = 1
    indicators = {}
    def on_start(self, ctx):
        ctx.history(ctx.symbol, count=1)
    def on_market(self, ctx):
        return None
def create_strategy(params):
    return Probe()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{
          .bars = {context(1'700'300'000'000LL).bar.value()},
          .symbol = "AAPL",
          .initialCapitalMicrodollars = 100'000'000,
          .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto advanced = execution.value()->advance();

  ASSERT_FALSE(advanced.ok());
  EXPECT_EQ(advanced.error().code, bte::core::ErrorCode::historyUnavailable);
  EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
}

TEST(PythonWorkerStrategyTest, rejectsWorkerCommandAndReturnsNoPartialBatch) {
  const std::string invalidStrategy = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=2)
        ctx.orders.close_position(ctx.symbol)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      invalidStrategy, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  const auto market =
      strategyResult.value()->onMarket(context(1'700'000'000'000LL));

  ASSERT_FALSE(market.ok());
  EXPECT_EQ(market.error().code, bte::core::ErrorCode::strategyCommandRejected)
      << market.error().message;
}

TEST(PythonWorkerStrategyTest,
     preservesStrategyRuntimeErrorWhenUnicodeTracebackIsTruncated) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        raise ValueError("中" * 20000)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  const auto market =
      strategyResult.value()->onMarket(context(1'700'000'000'000LL));

  ASSERT_FALSE(market.ok());
  EXPECT_EQ(market.error().code, bte::core::ErrorCode::strategyRuntimeError)
      << market.error().message;
  EXPECT_NE(market.error().message.find("中"), std::string::npos);
  EXPECT_LE(market.error().message.size(), 64U * 1024U);
}

TEST(PythonWorkerStrategyTest,
     rejectsUnsupportedOrderMethodAndPreservesCallbackAtomicity) {
  const std::string invalidStrategy = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=2)
        ctx.orders.limit_buy(ctx.symbol, quantity=2, limit_price=10)
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      invalidStrategy, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  using bte::core::Bar;
  using bte::core::Timestamp;
  auto execution = bte::engine::BacktestExecution::start(
      bte::engine::BacktestRequest{
          .bars = {Bar{
              .ts = Timestamp{std::chrono::milliseconds{1'700'500'000'000}},
              .open = 10.0,
              .high = 10.0,
              .low = 10.0,
              .close = 10.0,
              .volume = 10.0}},
          .symbol = "AAPL",
          .initialCapitalMicrodollars = 100'000'000,
          .quantityShares = 1},
      std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;

  const auto advanced = execution.value()->advance();

  ASSERT_FALSE(advanced.ok());
  EXPECT_EQ(advanced.error().code,
            bte::core::ErrorCode::strategyCommandRejected)
      << advanced.error().message;
  EXPECT_EQ(execution.value()->status(), bte::results::RunStatus::failed);
  EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
  EXPECT_TRUE(std::ranges::none_of(
      execution.value()->result().canonicalRecords, [](const auto &record) {
        return record.family == bte::results::RecordFamily::order ||
               record.family == bte::results::RecordFamily::fill ||
               record.family == bte::results::RecordFamily::portfolio;
      }));
}

TEST(PythonWorkerStrategyTest,
     validatesPythonOrderQuantityTypesAndPreservesCallbackAtomicity) {
  constexpr std::array<std::string_view, 8> invalidQuantities{
      "True",         "1.0", "1.5", "float('nan')",
      "float('inf')", "0",   "-1",  "1000000001"};
  for (const auto quantity : invalidQuantities) {
    const auto source =
        std::string{R"PY(STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=)PY"} +
        std::string{quantity} +
        ")\ndef create_strategy(params):\n    return Example()\n";
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

    using bte::core::Bar;
    using bte::core::Timestamp;
    auto execution = bte::engine::BacktestExecution::start(
        bte::engine::BacktestRequest{
            .bars = {Bar{
                .ts = Timestamp{std::chrono::milliseconds{1'700'500'000'000}},
                .open = 10.0,
                .high = 10.0,
                .low = 10.0,
                .close = 10.0,
                .volume = 10.0}},
            .symbol = "AAPL",
            .initialCapitalMicrodollars = 100'000'000,
            .quantityShares = 1},
        std::move(strategyResult).value());
    ASSERT_TRUE(execution.ok()) << execution.error().message;

    const auto advanced = execution.value()->advance();

    ASSERT_FALSE(advanced.ok()) << quantity;
    EXPECT_EQ(advanced.error().code,
              bte::core::ErrorCode::strategyCommandRejected)
        << quantity << ": " << advanced.error().message;
    EXPECT_EQ(execution.value()->status(), bte::results::RunStatus::failed);
    EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
    EXPECT_TRUE(std::ranges::none_of(
        execution.value()->result().canonicalRecords,
        [](const auto &record) {
          return record.family == bte::results::RecordFamily::order ||
                 record.family == bte::results::RecordFamily::fill ||
                 record.family == bte::results::RecordFamily::portfolio;
        }))
        << quantity;
  }
}

TEST(PythonWorkerStrategyTest,
     acceptsPythonOrderQuantityAtBothSupportedBoundaries) {
  constexpr std::array<std::pair<std::string_view, std::int64_t>, 2> quantities{
      {{"1", 1}, {"1000000000", 1'000'000'000}}};
  for (const auto &[expression, expected] : quantities) {
    const auto source =
        std::string{R"PY(STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        ctx.orders.buy_market(ctx.symbol, quantity=)PY"} +
        std::string{expression} +
        ")\ndef create_strategy(params):\n    return Example()\n";
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

    const auto commands =
        strategyResult.value()->onMarket(context(1'700'500'000'000LL));

    ASSERT_TRUE(commands.ok()) << commands.error().message;
    ASSERT_EQ(commands.value().size(), 1U);
    EXPECT_EQ(commands.value().front().kind, StrategyCommandKind::buyMarket);
    EXPECT_EQ(commands.value().front().quantityShares, expected);
  }
}

TEST(PythonWorkerStrategyTest,
     startupFailuresRetainBoundedStrategySourceLocations) {
  const std::array cases{
      std::pair{std::string{"STOCKBT_API_VERSION = \"1\"\n"
                            "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
                            "def create_strategy(:\n    pass\n"},
                std::pair{bte::core::ErrorCode::strategySyntaxError,
                          std::string{"strategy.py:3:"}}},
      std::pair{std::string{"STOCKBT_API_VERSION = \"1\"\n"
                            "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
                            "import subprocess\n"
                            "def create_strategy(params): return None\n"},
                std::pair{bte::core::ErrorCode::strategyImportNotAllowed,
                          std::string{"strategy.py:3:"}}},
      std::pair{std::string{"STOCKBT_API_VERSION = \"1\"\n"
                            "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
                            "raise RuntimeError('module boom')\n"
                            "def create_strategy(params): return None\n"},
                std::pair{bte::core::ErrorCode::strategyLoadFailed,
                          std::string{"module boom"}}},
      std::pair{std::string{"STOCKBT_API_VERSION = \"1\"\n"
                            "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
                            "class Example:\n"
                            "    max_history_bars = 1\n"
                            "    indicators = {}\n"
                            "def create_strategy(params):\n"
                            "    raise ValueError('factory boom')\n"},
                std::pair{bte::core::ErrorCode::strategyFactoryFailed,
                          std::string{"factory boom"}}},
  };
  for (const auto &[source, expected] : cases) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);

    ASSERT_FALSE(strategyResult.ok());
    EXPECT_EQ(strategyResult.error().code, expected.first);
    EXPECT_NE(strategyResult.error().message.find(expected.second),
              std::string::npos)
        << strategyResult.error().message;
    EXPECT_LE(strategyResult.error().message.size(), 64U * 1024U);
  }
}

TEST(PythonWorkerStrategyTest, rejectsInvalidSourceWithoutReturningStrategy) {
  const std::string invalidSource = "import os\n";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      invalidSource, parameters(), true);

  ASSERT_FALSE(strategyResult.ok());
  EXPECT_EQ(strategyResult.error().code,
            bte::core::ErrorCode::strategyImportNotAllowed);
  EXPECT_TRUE(
      strategyResult.error().message.starts_with("StrategyImportNotAllowed:"));
}

TEST(PythonWorkerStrategyTest, reportsStableSyntaxAndApiVersionErrorCodes) {
  const std::array<std::pair<std::string, std::string>, 2> failures{{
      {"def create_strategy(:\n    pass\n", "StrategySyntaxError:"},
      {"STOCKBT_API_VERSION = \"9\"\n"
       "STOCKBT_TEMPLATE_VERSION = \"1.0.0\"\n"
       "def create_strategy(params): return None\n",
       "UnsupportedStrategyApiVersion:"},
  }};
  for (const auto &[source, expectedCode] : failures) {
    const auto result = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
        parameters(), true);
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.error().code,
              expectedCode.starts_with("StrategySyntaxError")
                  ? bte::core::ErrorCode::strategySyntaxError
                  : bte::core::ErrorCode::unsupportedStrategyApiVersion);
    EXPECT_TRUE(result.error().message.starts_with(expectedCode))
        << result.error().message;
  }
}

#if defined(BTE_TEST_PYTHON_RESULT_REPLAY)
TEST(PythonWorkerStrategyTest,
     schemaThreePythonRunPersistsAndReplaySupportsIndexedSeek) {
  QTemporaryDir directory;
  ASSERT_TRUE(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto sourceDirectory = root / "Source";
  std::filesystem::create_directories(sourceDirectory);
  std::ofstream csv{sourceDirectory / "SYN.csv"};
  csv << "symbol,ts,open,high,low,close,volume,schemaName\n"
         "SYN,2024-01-02 00:00:00+00:00,100,101,99,100,1000,ohlcv-1h\n"
         "SYN,2024-01-02 01:00:00+00:00,101,102,100,101,1100,ohlcv-1h\n"
         "SYN,2024-01-02 02:00:00+00:00,102,103,101,102,1200,ohlcv-1h\n";
  csv.close();
  ASSERT_TRUE(csv.good());

  const auto built = bte::data::buildReleaseSnapshot({
      .sourceDirectory = sourceDirectory,
      .storeDirectory = root / "Data",
      .symbols = {"SYN"},
      .rowsPerSegment = 2,
      .calendarHash = std::string(64, 'a'),
      .splitManifestHash = std::string(64, 'b'),
  });
  ASSERT_TRUE(built.ok()) << built.error().message;
  auto reader = bte::data::ReleaseSnapshotReader::open(
      root / "Data", built.value().snapshotId);
  ASSERT_TRUE(reader.ok()) << reader.error().message;
  const auto start = bte::core::time::parseIso8601("2024-01-02 00:00:00+00:00");
  const auto end = bte::core::time::parseIso8601("2024-01-02 03:00:00+00:00");
  ASSERT_TRUE(start.ok());
  ASSERT_TRUE(end.ok());
  auto selection = reader.value()->select({
      .symbols = {"SYN"},
      .range = {.start = start.value(), .end = end.value()},
      .timeframe = "ohlcv-1h",
  });
  ASSERT_TRUE(selection.ok()) << selection.error().message;
  ASSERT_EQ(selection.value().bars.size(), 3U);

  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def __init__(self):
        self.submitted = False
    def on_market(self, ctx):
        if not self.submitted:
            ctx.orders.buy_market(ctx.symbol, quantity=2)
            self.submitted = True
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

  std::vector<bte::core::Bar> bars;
  bars.reserve(selection.value().bars.size());
  for (const auto &bar : selection.value().bars) {
    bars.push_back({
        .ts = bar.timestamp,
        .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
        .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
        .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
        .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
        .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0,
    });
  }

  auto descriptor = bte::results::RunDescriptor{
      .schemaVersion = 3,
      .universe = {"SYN"},
      .range = {.start = selection.value().bars.front().timestamp,
                .end = selection.value().bars.back().timestamp +
                       std::chrono::hours{1}},
      .initialCapitalMicrodollars = 1'000'000'000,
      .strategyId = "python-integration",
      .strategyHash = bte::core::sha256(source),
      .dataSelection = selection.value().identity,
  };
  auto &provenance = descriptor.provenance;
  provenance.engineBuild = "test-build";
  provenance.timeframe = "ohlcv-1h";
  provenance.costProfile = "retailUsEquityV1";
  provenance.commissionRatePartsPerBillion = 0;
  provenance.slippageRatePartsPerBillion = 100'000;
  provenance.seed = 0;
  provenance.strategyMode = bte::results::StrategyMode::python;
  provenance.apiVersion = "1";
  provenance.templateVersion = "1.0.0";
  provenance.canonicalParametersJson =
      R"({"fast_period":2,"quantity":2,"slow_period":3})";
  provenance.sourceUtf8 = source;
  provenance.sourceHash = bte::core::sha256(source);
  for (const auto *key :
       {"aggregationPolicy", "costs", "dataSelection", "engineBuild",
        "numericPolicy", "runtimeProfile", "runtimePackages", "seed",
        "strategyApi", "strategyArtifact", "strategyMode", "strategyTemplate",
        "timeframe"}) {
    provenance.provenanceAvailability.emplace(
        key, bte::results::ProvenanceAvailabilityState::recorded);
  }

  const auto packageNames = std::array{
      std::pair{"CPython", "3.14.9"},
      std::pair{"numpy", "2.5.4"},
      std::pair{"pandas", "3.0.6"},
      std::pair{"python-dateutil", "2.9.0.post0"},
      std::pair{"six", "1.17.0"},
      std::pair{"stockbt", "1"},
      std::pair{"tzdata", "2026.5"},
  };
  auto components = nlohmann::json::array();
  auto &runtime = provenance.runtime.emplace();
  runtime.profileId = "test-runtime-profile";
  runtime.pythonVersion = "3.14.9";
  runtime.pythonAbi = "cp314";
  runtime.stockbtSourceHash = bte::core::sha256("stockbt-test-source");
  for (const auto &[name, version] : packageNames) {
    const auto hash = std::string{name} == "stockbt"
                          ? runtime.stockbtSourceHash
                          : bte::core::sha256(std::string{name} + version);
    runtime.packages.push_back({
        .name = name,
        .version = version,
        .artifactHash = hash,
    });
    components.push_back({
        {"artifactSha256", hash},
        {"licenses", nlohmann::json::array({"Apache-2.0"})},
        {"name", name},
        {"upstreamUrl", "https://example.invalid/test-artifact"},
        {"version", version},
    });
  }
  const auto runtimeManifest = bte::core::serializeCanonicalJson(nlohmann::json{
      {"architecture", "arm64"},
      {"components", std::move(components)},
      {"installedFiles",
       nlohmann::json::array({{{"path", "python/bin/python3"},
                               {"sha256", bte::core::sha256("python")}}})},
      {"platform", "macos"},
      {"profileBuilderVersion", "test"},
      {"profileId", runtime.profileId},
      {"pythonAbi", runtime.pythonAbi},
      {"pythonExecutable", "python/bin/python3"},
      {"pythonVersion", runtime.pythonVersion},
      {"schemaVersion", 1},
      {"stockbtApiVersion", "1"},
      {"stockbtSourceSha256", runtime.stockbtSourceHash},
  });
  ASSERT_TRUE(runtimeManifest.ok()) << runtimeManifest.error().message;
  runtime.canonicalManifestJson = runtimeManifest.value();
  runtime.manifestHash = bte::core::sha256(runtime.canonicalManifestJson);

  auto store = bte::results::ResultStore::open(root / "Results", root / "Data");
  ASSERT_TRUE(store.ok()) << store.error().message;
  const auto recorded = bte::engine::runBacktestAndRecord(
      {.bars = std::move(bars),
       .symbol = "SYN",
       .initialCapitalMicrodollars = 1'000'000'000,
       .quantityShares = 2},
      std::move(strategyResult).value(), *store.value(), descriptor);
  ASSERT_TRUE(recorded.ok()) << recorded.error().message;
  ASSERT_TRUE(recorded.value().backtest.has_value());
  EXPECT_EQ(recorded.value().backtest->fills.size(), 1U);

  auto pacedStrategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(pacedStrategyResult.ok()) << pacedStrategyResult.error().message;
  std::vector<bte::core::Bar> pacedBars;
  pacedBars.reserve(selection.value().bars.size());
  for (const auto &bar : selection.value().bars) {
    pacedBars.push_back({
        .ts = bar.timestamp,
        .open = static_cast<double>(bar.openNanodollars) / 1'000'000'000.0,
        .high = static_cast<double>(bar.highNanodollars) / 1'000'000'000.0,
        .low = static_cast<double>(bar.lowNanodollars) / 1'000'000'000.0,
        .close = static_cast<double>(bar.closeNanodollars) / 1'000'000'000.0,
        .volume = static_cast<double>(bar.volumeMicroshares) / 1'000'000.0,
    });
  }
  auto pacedStore =
      bte::results::ResultStore::open(root / "PacedResults", root / "Data");
  ASSERT_TRUE(pacedStore.ok()) << pacedStore.error().message;
  auto pacedExecution = bte::engine::BacktestExecution::startRecorded(
      {.bars = std::move(pacedBars),
       .symbol = "SYN",
       .initialCapitalMicrodollars = 1'000'000'000,
       .quantityShares = 2},
      std::move(pacedStrategyResult).value(), *pacedStore.value(), descriptor);
  ASSERT_TRUE(pacedExecution.ok()) << pacedExecution.error().message;
  while (pacedExecution.value()->status() == bte::results::RunStatus::running) {
    ASSERT_TRUE(pacedExecution.value()->advance().ok());
  }
  const auto pacedRecorded = pacedExecution.value()->finalizeRecorded();
  ASSERT_TRUE(pacedRecorded.ok()) << pacedRecorded.error().message;
  ASSERT_TRUE(pacedStore.value()
                  ->publishDraft(pacedRecorded.value().persisted.resultId)
                  .ok());
  ASSERT_TRUE(
      store.value()->publishDraft(recorded.value().persisted.resultId).ok());

  const auto batchStored =
      store.value()->openResult(recorded.value().persisted.resultId);
  const auto pacedStored =
      pacedStore.value()->openResult(pacedRecorded.value().persisted.resultId);
  ASSERT_TRUE(batchStored.ok()) << batchStored.error().message;
  ASSERT_TRUE(pacedStored.ok()) << pacedStored.error().message;
  EXPECT_EQ(batchStored.value().records, pacedStored.value().records);
  EXPECT_EQ(batchStored.value().canonicalResultHash,
            pacedStored.value().canonicalResultHash);

  const auto unavailableRuntime =
      bte::bindings::python::discoverManagedRuntime(root / "MissingRuntime");
  ASSERT_FALSE(unavailableRuntime.ok());
  EXPECT_EQ(unavailableRuntime.error().code,
            bte::core::ErrorCode::runtimeUnavailable);
  const auto processStartsBeforeReplay =
      bte::bindings::python::testing::managedWorkerProcessStartCount();
  auto replay = bte::bindings::ResultReplay::open(
      root / "Results", root / "Data", recorded.value().persisted.resultId,
      bte::bindings::ResultReplayTimeframe::hourly);
  ASSERT_TRUE(replay.ok()) << replay.error().message;
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            processStartsBeforeReplay);
  ASSERT_EQ(replay.value()->totalFrames(), 3U);
  EXPECT_TRUE(replay.value()->seek(0));
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            processStartsBeforeReplay);
  EXPECT_TRUE(replay.value()->current()->fills.empty());
  EXPECT_TRUE(replay.value()->seek(1));
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            processStartsBeforeReplay);
  ASSERT_EQ(replay.value()->current()->fills.size(), 1U);
  EXPECT_EQ(replay.value()->current()->fills.front().quantityShares, 2);
  EXPECT_DOUBLE_EQ(replay.value()->current()->fills.front().price, 101.0101);
  EXPECT_TRUE(replay.value()->seek(0));
  EXPECT_EQ(bte::bindings::python::testing::managedWorkerProcessStartCount(),
            processStartsBeforeReplay);
  EXPECT_EQ(replay.value()->current()->candle.close, 100.0);
}
#endif

TEST(PythonWorkerStrategyTest, cancellationStopsWorkerAndRollsBackActiveBar) {
  const std::string loopingStrategy = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        while True:
            pass
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      loopingStrategy, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto request = bte::engine::BacktestRequest{
      .bars = {context(1'700'000'000'000LL).bar.value()},
      .symbol = "AAPL",
      .initialCapitalMicrodollars = 100'000'000,
      .quantityShares = 1,
      .selectableStrategy = std::nullopt};
  auto execution = bte::engine::BacktestExecution::start(
      std::move(request), std::move(strategyResult).value());
  ASSERT_TRUE(execution.ok()) << execution.error().message;
  bte::core::CancellationSource cancellation;
  auto cancelRequest = std::async(std::launch::async, [&cancellation] {
    std::this_thread::sleep_for(std::chrono::milliseconds{80});
    cancellation.requestCancellation();
  });

  const auto advanced = execution.value()->advance(cancellation.token());
  cancelRequest.get();

  ASSERT_FALSE(advanced.ok());
  EXPECT_EQ(advanced.error().code, bte::core::ErrorCode::cancelled);
  EXPECT_EQ(execution.value()->status(), bte::results::RunStatus::canceled);
  EXPECT_EQ(execution.value()->result().barsProcessed, 0U);
  EXPECT_TRUE(execution.value()->result().fills.empty());
  EXPECT_TRUE(std::ranges::none_of(
      execution.value()->result().canonicalRecords, [](const auto &record) {
        return record.family == bte::results::RecordFamily::order ||
               record.family == bte::results::RecordFamily::fill ||
               record.family == bte::results::RecordFamily::portfolio;
      }));
  const auto &records = execution.value()->result().canonicalRecords;
  const auto terminal = std::ranges::find_if(records, [](const auto &record) {
    return record.family == bte::results::RecordFamily::terminalDiagnostic;
  });
  ASSERT_NE(terminal, records.end());
  EXPECT_NE(terminal->text.find(R"("errorCode":"Canceled")"),
            std::string::npos);
  EXPECT_NE(terminal->text.find(R"("hook":"on_market")"), std::string::npos);
}

TEST(PythonWorkerStrategyTest,
     cancellationDuringOnFillProducesTypedTerminalDiagnostic) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();

  const auto result = strategyResult.value()->onFill(
      {.timestamp = context(1'700'000'000'000LL).bar->ts,
       .side = bte::strategy::StrategyFillSide::buy,
       .quantityShares = 1,
       .priceNanodollars = 1'000'000'000,
       .amountMicrodollars = 1'000'000},
      context(1'700'000'000'000LL), cancellation.token());

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::cancelled);
  const auto diagnostics = strategyResult.value()->takeDiagnostics();
  const auto terminal =
      std::ranges::find_if(diagnostics.records, [](const auto &record) {
        return record.kind == bte::strategy::StrategyDiagnosticKind::terminal;
      });
  ASSERT_NE(terminal, diagnostics.records.end());
  EXPECT_EQ(terminal->errorCode, "Canceled");
  EXPECT_EQ(terminal->hook, "on_fill");
}

TEST(PythonWorkerStrategyTest,
     cancellationDuringOnStartProducesTypedTerminalDiagnostic) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  const bte::strategy::StrategyContext startContext{
      .symbol = "AAPL",
      .bar = std::nullopt,
      .cashMicrodollars = 100'000'000,
      .equityMicrodollars = 100'000'000,
      .positionShares = 0,
      .markPriceNanodollars = std::nullopt};
  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();

  const auto result =
      strategyResult.value()->onStart(startContext, cancellation.token());

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::cancelled);
  const auto diagnostics = strategyResult.value()->takeDiagnostics();
  const auto terminal =
      std::ranges::find_if(diagnostics.records, [](const auto &record) {
        return record.kind == bte::strategy::StrategyDiagnosticKind::terminal;
      });
  ASSERT_NE(terminal, diagnostics.records.end());
  EXPECT_EQ(terminal->errorCode, "Canceled");
  EXPECT_EQ(terminal->hook, "warmup");
}

TEST(PythonWorkerStrategyTest,
     rejectsInvalidEngineFillBeforeSendingTheCallback) {
  const auto timestamp = context(1'700'000'000'000LL).bar->ts;
  const std::array invalidFills{
      bte::strategy::StrategyFill{.timestamp = timestamp,
                                  .side = bte::strategy::StrategyFillSide::buy,
                                  .quantityShares = 0,
                                  .priceNanodollars = 1'000'000'000,
                                  .amountMicrodollars = 1'000'000},
      bte::strategy::StrategyFill{
          .timestamp = timestamp,
          .side = static_cast<bte::strategy::StrategyFillSide>(255),
          .quantityShares = 1,
          .priceNanodollars = 1'000'000'000,
          .amountMicrodollars = 1'000'000},
      bte::strategy::StrategyFill{.timestamp = timestamp,
                                  .side = bte::strategy::StrategyFillSide::sell,
                                  .quantityShares = 1,
                                  .priceNanodollars = 0,
                                  .amountMicrodollars = 1'000'000},
      bte::strategy::StrategyFill{.timestamp = timestamp,
                                  .side = bte::strategy::StrategyFillSide::sell,
                                  .quantityShares = 1,
                                  .priceNanodollars = 1'000'000'000,
                                  .amountMicrodollars = 0},
  };

  for (const auto &invalidFill : invalidFills) {
    auto strategyResult = PythonWorkerStrategy::createForTesting(
        BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
        validStrategySource, parameters(), true);
    ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;

    const auto result = strategyResult.value()->onFill(
        invalidFill, context(1'700'000'000'000LL));

    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.error().code,
              bte::core::ErrorCode::strategyContractViolation);
    const auto diagnostics = strategyResult.value()->takeDiagnostics();
    const auto terminal =
        std::ranges::find_if(diagnostics.records, [](const auto &record) {
          return record.kind == bte::strategy::StrategyDiagnosticKind::terminal;
        });
    ASSERT_NE(terminal, diagnostics.records.end());
    EXPECT_EQ(terminal->hook, "on_fill");
    EXPECT_EQ(terminal->errorCode, "WorkerCallbackFailure");
  }
}

TEST(PythonWorkerStrategyTest,
     serializesSellFillsAndOptionalMarketContextFields) {
  const std::string source = R"python(
STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"
class Example:
    max_history_bars = 1
    indicators = {}
    def on_market(self, ctx):
        position = ctx.portfolio.positions.get(ctx.symbol)
        ctx.log.info("market-context", fast=ctx.indicators["fast"],
                     slow=ctx.indicators["slow"],
                     mark_price=None if position is None else position.mark_price,
                     quantity=0 if position is None else position.quantity_shares)
    def on_fill(self, fill, ctx):
        ctx.log.info("fill-context", side=fill["side"],
                     quantity=fill["quantity_shares"], amount=fill["amount"])
def create_strategy(params):
    return Example()
)python";
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH, source,
      parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  auto *pythonStrategy =
      dynamic_cast<PythonWorkerStrategy *>(strategyResult.value().get());
  ASSERT_NE(pythonStrategy, nullptr);

  const std::array indicators{
      bte::strategy::StrategyIndicatorValue{
          .name = "fast",
          .value =
              bte::indicators::IndicatorValue{
                  .value = 101.25,
                  .domain = bte::indicators::NumericDomain::price}},
      bte::strategy::StrategyIndicatorValue{.name = "slow",
                                            .value = std::nullopt}};
  auto marketContext = context(1'700'000'000'000LL, 3);
  marketContext.markPriceNanodollars.reset();
  marketContext.indicatorValues = indicators;

  const auto market = strategyResult.value()->onMarket(marketContext);
  ASSERT_TRUE(market.ok()) << market.error().message;
  EXPECT_TRUE(market.value().empty());

  const auto fill =
      bte::strategy::StrategyFill{.timestamp = marketContext.bar->ts,
                                  .side = bte::strategy::StrategyFillSide::sell,
                                  .quantityShares = 2,
                                  .priceNanodollars = 11'000'000'000,
                                  .amountMicrodollars = 22'000'000};
  ASSERT_TRUE(strategyResult.value()->onFill(fill, marketContext).ok());
  auto finishContext = marketContext;
  finishContext.bar.reset();
  finishContext.markPriceNanodollars.reset();
  ASSERT_TRUE(strategyResult.value()->onFinish(finishContext).ok());

  const auto diagnostics = pythonStrategy->diagnostics();
  ASSERT_EQ(diagnostics.structuredLogs.size(), 2U);
  const auto &marketFields = diagnostics.structuredLogs[0].at("fields");
  EXPECT_EQ(marketFields.at("fast"), 101.25);
  EXPECT_TRUE(marketFields.at("slow").is_null());
  EXPECT_TRUE(marketFields.at("mark_price").is_null());
  EXPECT_EQ(marketFields.at("quantity"), 3);
  const auto &fillFields = diagnostics.structuredLogs[1].at("fields");
  EXPECT_EQ(fillFields.at("side"), "sell");
  EXPECT_EQ(fillFields.at("quantity"), 2);
  EXPECT_DOUBLE_EQ(fillFields.at("amount"), 22.0);
}

TEST(PythonWorkerStrategyTest,
     cancellationDuringOnFinishProducesTypedTerminalDiagnostic) {
  auto strategyResult = PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      validStrategySource, parameters(), true);
  ASSERT_TRUE(strategyResult.ok()) << strategyResult.error().message;
  bte::core::CancellationSource cancellation;
  cancellation.requestCancellation();

  const auto result = strategyResult.value()->onFinish(
      context(1'700'000'000'000LL), cancellation.token());

  ASSERT_FALSE(result.ok());
  EXPECT_EQ(result.error().code, bte::core::ErrorCode::cancelled);
  const auto diagnostics = strategyResult.value()->takeDiagnostics();
  const auto terminal =
      std::ranges::find_if(diagnostics.records, [](const auto &record) {
        return record.kind == bte::strategy::StrategyDiagnosticKind::terminal;
      });
  ASSERT_NE(terminal, diagnostics.records.end());
  EXPECT_EQ(terminal->errorCode, "Canceled");
  EXPECT_EQ(terminal->hook, "on_finish");
}
#else
TEST(PythonWorkerStrategyTest, pythonWorkerRequiresPosixProcessSupport) {
  GTEST_SKIP() << "Python Strategy workers require POSIX descriptor passing.";
}
#endif

} // namespace

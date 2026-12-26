#include "Bte/Frontend/StrategyTab.h"
#include <initializer_list>

#include "Bte/Core/CanonicalJson.h"
#include "Bte/Core/Digest.h"
#include "DesktopTabStyle.h"
#include "PythonSourceEditor.h"
#include "SymbolPicker.h"

#include <QChar>
#include <QComboBox>
#include <QDateEdit>
#include <QDebug>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFont>
#include <QFuture> // IWYU pragma: keep
#include <QFutureWatcher>
#include <QHBoxLayout>
#include <QLabel>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
#include <QStandardPaths>
#include <QStringDecoder>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>
#include <QVariant>
#include <QWidget>
#include <QtConcurrent/QtConcurrentRun>
#include <QtCore/Qt>
#include <QtCore/qbytearray.h>
#include <QtCore/qcoreapplication.h>
#include <QtCore/qfiledevice.h>
#include <QtCore/qiodevice.h>
#include <QtGlobal>
#include <cstdint>
#include <exception>
#include <map>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <nlohmann/detail/input/json_sax.hpp> // IWYU pragma: keep
#include <nlohmann/detail/json_ref.hpp>
#include <nlohmann/detail/output/serializer.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>
#include <optional>
#include <string>
#include <system_error>
#include <tuple> // IWYU pragma: keep
#include <utility>
#include <vector> // IWYU pragma: keep

namespace bte::frontend {
namespace {

constexpr std::size_t maximumStrategySourceBytes =
    std::size_t{1024} * std::size_t{1024};
constexpr std::size_t maximumDraftJsonBytes =
    maximumStrategySourceBytes * 6U + 1024U;
constexpr auto draftShutdownLockWaitMilliseconds = 2'000;
constexpr auto draftSchemaVersion = 1;

constexpr auto sampleSource = R"PY(import stockbt

STOCKBT_API_VERSION = "1"
STOCKBT_TEMPLATE_VERSION = "1.0.0"

def create_strategy(params):
    # Edit the strategy settings here. Older scripts can still use params.
    fast_period = 5
    slow_period = 20
    quantity = 1
    debug = True

    def log(message):
        if debug:
            print(message, flush=True)

    class SmaCrossover:
        max_history_bars = slow_period
        indicators = {
            "fast": stockbt.SMA("fast", period=fast_period),
            "slow": stockbt.SMA("slow", period=slow_period),
        }

        def __init__(self):
            self.previous = None
            self.bars_seen = 0

        def on_start(self, ctx):
            log(f"[START] {ctx.symbol} SMA {fast_period}/{slow_period}")

        def on_market(self, ctx):
            self.bars_seen += 1
            fast = ctx.indicators["fast"]
            slow = ctx.indicators["slow"]
            if fast is None or slow is None:
                if self.bars_seen == 1:
                    log(f"[WARMUP] Waiting for SMA {slow_period}")
                return

            previous = self.previous
            self.previous = (fast, slow)
            if previous is None:
                log(f"[READY] {ctx.symbol} fast={fast:.2f} slow={slow:.2f}")
                return

            previous_fast, previous_slow = previous
            position = ctx.portfolio.positions.get(ctx.symbol)
            shares = 0 if position is None else position.quantity_shares

            if shares == 0 and previous_fast <= previous_slow and fast > slow:
                ctx.orders.buy_market(ctx.symbol, quantity=quantity)
                log(f"[BUY SIGNAL] {ctx.symbol} fast={fast:.2f} slow={slow:.2f}")
            elif shares > 0 and previous_fast >= previous_slow and fast < slow:
                ctx.orders.close_position(ctx.symbol)
                log(f"[EXIT SIGNAL] {ctx.symbol} fast={fast:.2f} slow={slow:.2f}")

        def on_fill(self, fill, ctx):
            log(f"[FILL] {ctx.symbol} {fill['side']} shares={fill['quantity_shares']}")

        def on_finish(self, ctx):
            log(f"[FINISH] {ctx.symbol} bars={self.bars_seen}")

    return SmaCrossover()
)PY";

struct StrategyDraft final {
  QString source;
  int fastPeriod = 5;
  int slowPeriod = 20;
  int quantity = 1;
};

QString normalizedSource(QString source) {
  source.replace("\r\n", "\n");
  source.replace('\r', '\n');
  return source;
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

core::Result<std::optional<std::string>>
draftDiskFingerprint(const std::filesystem::path &path) {
  std::error_code error;
  const auto exists = std::filesystem::exists(path, error);
  if (error) {
    return core::makeError(core::ErrorCode::permissionDenied,
                           "Unable to inspect the Strategy draft file");
  }
  if (!exists) {
    return std::optional<std::string>{};
  }
  QFile file{QString::fromStdString(path.string())};
  if (!file.open(QIODevice::ReadOnly)) {
    return core::makeError(core::ErrorCode::permissionDenied,
                           "Unable to read the Strategy draft file");
  }
  const auto fileSize = file.size();
  if (fileSize < 0 || fileSize > static_cast<qint64>(maximumDraftJsonBytes)) {
    return core::makeError(core::ErrorCode::invalidArgument,
                           "Strategy draft exceeds the maximum supported size");
  }
  const auto bytes = file.read(static_cast<qint64>(maximumDraftJsonBytes) + 1);
  if (file.error() != QFileDevice::NoError || bytes.size() != fileSize ||
      static_cast<std::size_t>(bytes.size()) > maximumDraftJsonBytes) {
    return core::makeError(core::ErrorCode::permissionDenied,
                           "Unable to read the complete Strategy draft file");
  }
  return std::optional<std::string>{core::sha256(bytes.toStdString())};
}

std::optional<StrategyDraft> readDraft(const std::filesystem::path &path) {
  QFile file{QString::fromStdString(path.string())};
  if (!file.open(QIODevice::ReadOnly)) {
    return std::nullopt;
  }
  const auto fileSize = file.size();
  if (fileSize < 0 || fileSize > static_cast<qint64>(maximumDraftJsonBytes)) {
    return std::nullopt;
  }
  const auto bytes = file.read(static_cast<qint64>(maximumDraftJsonBytes) + 1);
  if (file.error() != QFileDevice::NoError || bytes.size() != fileSize ||
      static_cast<std::size_t>(bytes.size()) > maximumDraftJsonBytes) {
    return std::nullopt;
  }
  const auto parsed =
      nlohmann::json::parse(bytes.toStdString(), nullptr, false);
  if (parsed.is_discarded() || !parsed.is_object() ||
      !parsed.contains("schemaVersion") ||
      !parsed["schemaVersion"].is_number_integer() ||
      parsed["schemaVersion"] != draftSchemaVersion ||
      !parsed.contains("source") || !parsed["source"].is_string() ||
      !parsed.contains("fastPeriod") ||
      !parsed["fastPeriod"].is_number_integer() ||
      !parsed.contains("slowPeriod") ||
      !parsed["slowPeriod"].is_number_integer() ||
      !parsed.contains("quantity") || !parsed["quantity"].is_number_integer()) {
    return std::nullopt;
  }
  const auto source = QString::fromUtf8(
      QByteArray::fromStdString(parsed["source"].get<std::string>()));
  const auto sourceBytes = normalizedSource(source).toUtf8();
  if (source.contains(QChar::Null) || sourceBytes.size() < 1 ||
      static_cast<std::size_t>(sourceBytes.size()) >
          maximumStrategySourceBytes) {
    return std::nullopt;
  }
  const auto boundedInteger =
      [](const nlohmann::json &value, const std::int64_t minimum,
         const std::int64_t maximum) -> std::optional<std::int64_t> {
    if (value.is_number_unsigned()) {
      const auto number = value.get<std::uint64_t>();
      if (maximum < 0 || number > static_cast<std::uint64_t>(maximum) ||
          (minimum > 0 && number < static_cast<std::uint64_t>(minimum))) {
        return std::nullopt;
      }
      return static_cast<std::int64_t>(number);
    }
    const auto number = value.get<std::int64_t>();
    if (number < minimum || number > maximum) {
      return std::nullopt;
    }
    return number;
  };
  const auto fast = boundedInteger(parsed["fastPeriod"], 1, 10'000);
  const auto slow = boundedInteger(parsed["slowPeriod"], 1, 10'000);
  const auto quantity = boundedInteger(parsed["quantity"], 1, 1'000'000'000);
  if (!fast.has_value() || !slow.has_value() || !quantity.has_value() ||
      *fast >= *slow) {
    return std::nullopt;
  }
  return StrategyDraft{.source = normalizedSource(source),
                       .fastPeriod = static_cast<int>(*fast),
                       .slowPeriod = static_cast<int>(*slow),
                       .quantity = static_cast<int>(*quantity)};
}

QByteArray draftBytes(const StrategyDraft &draft) {
  const nlohmann::json value{
      {"fastPeriod", draft.fastPeriod},
      {"quantity", draft.quantity},
      {"schemaVersion", draftSchemaVersion},
      {"slowPeriod", draft.slowPeriod},
      {"source", draft.source.toUtf8().toStdString()},
  };
  return QByteArray::fromStdString(
      value.dump(-1, ' ', false, nlohmann::json::error_handler_t::strict));
}

bool writeAtomically(const std::filesystem::path &path,
                     const QByteArray &bytes) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  if (error) {
    return false;
  }
  QSaveFile file{QString::fromStdString(path.string())};
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    file.cancelWriting();
    return false;
  }
  return file.commit();
}

QString validationErrorText(const core::Error &error) {
  return QString::fromStdString(error.message);
}

core::Result<void>
validationWorkerFailure(const char *detail = nullptr) noexcept {
  try {
    auto message = std::string{"validation worker failed"};
    if (detail != nullptr) {
      message.append(": ");
      message.append(detail);
    }
    return core::Result<void>{
        core::makeError(core::ErrorCode::internal, std::move(message))};
  } catch (...) {
    auto error = core::Error{};
    error.code = core::ErrorCode::internal;
    return core::Result<void>{std::move(error)};
  } // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.
}

core::Result<void>
runValidationSafely(const StrategyTab::ValidationRunner &runner,
                    const bindings::PythonStrategyConfiguration &configuration,
                    const core::CancellationToken &cancellation) noexcept {
  try {
    return runner(configuration, cancellation);
  } catch (const std::exception &error) {
    return validationWorkerFailure(error.what());
  } catch (...) {
    return validationWorkerFailure();
  }
}

} // namespace

struct StrategyTab::State final {
  using ValidationResult = core::Result<void>;

  State() = default;
  ~State() {
    validationCancellation.requestCancellation();
    validationWatcher.waitForFinished();
  }

  State(const State &) = delete;
  State &operator=(const State &) = delete;
  State(State &&) = delete;
  State &operator=(State &&) = delete;

  StrategyTab *owner = nullptr;
  std::filesystem::path draftDirectory;
  ValidationRunner validationRunner;
  ConsentProvider consentProvider;
  StrategyDraft restoredDraft;
  QPlainTextEdit *editor = nullptr;
  QPushButton *saveDraft = nullptr;
  QPushButton *loadSource = nullptr;
  QPushButton *exportSource = nullptr;
  QPushButton *validate = nullptr;
  QPushButton *cancelValidation = nullptr;
  QPushButton *useInBacktest = nullptr;
  QPushButton *run = nullptr;
  QLabel *draftStatus = nullptr;
  QLabel *status = nullptr;
  QToolButton *diagnosticsDisclosure = nullptr;
  QPlainTextEdit *diagnostics = nullptr;
  QTimer *draftTimer = nullptr;
  QFutureWatcher<ValidationResult> validationWatcher;
  core::CancellationSource validationCancellation;
  QString savedFingerprint;
  std::optional<std::string> savedDiskFingerprint;
  bool savedDiskFingerprintAvailable = true;
  std::uint64_t draftGeneration = 0;
  std::uint64_t validationGeneration = 0;
  std::uint64_t runGeneration = 0;
  bool runActive = false;
  bool loadingDraft = false;
  bool closing = false;
  bool discardDraftOnShutdown = false;
  bool preserveUnrecoverableDrafts = false;
};

namespace {

StrategyDraft currentDraft(const StrategyTab::State &state) {
  return {.source = normalizedSource(state.editor->toPlainText()),
          .fastPeriod = state.restoredDraft.fastPeriod,
          .slowPeriod = state.restoredDraft.slowPeriod,
          .quantity = state.restoredDraft.quantity};
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

QByteArray fingerprint(const StrategyDraft &draft) { return draftBytes(draft); }

QString consentKey(const std::string &sourceHash) {
  return QString{"pythonStrategy/consent/api-1/%1"}.arg(
      QString::fromStdString(sourceHash));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

bool requestSourceConsent(const std::string &sourceHash) {
  QSettings settings;
  const auto key = consentKey(sourceHash);
  if (settings.value(key, false).toBool()) {
    return true;
  }
  QMessageBox dialog{QMessageBox::Warning,
                     QObject::tr("Allow Python Script code?"),
                     QObject::tr("Python strategies run trusted local code. "
                                 "They are not sandboxed and may access the "
                                 "same account and files as this application."),
                     QMessageBox::NoButton};
  dialog.setInformativeText(QObject::tr("API version: 1\nSource SHA-256: %1")
                                .arg(QString::fromStdString(sourceHash)));
  auto *allow = dialog.addButton(QObject::tr("Allow this source"),
                                 QMessageBox::AcceptRole);
  dialog.addButton(QMessageBox::Cancel);
  dialog.exec();
  if (dialog.clickedButton() != allow) {
    return false;
  }
  settings.setValue(key, true);
  settings.sync();
  return settings.status() == QSettings::NoError;
}

bool confirmBufferReplacement(StrategyTab::State &state) {
  if (fingerprint(currentDraft(state)) == state.savedFingerprint) {
    return true;
  }
  QMessageBox dialog{QMessageBox::Warning,
                     QObject::tr("Unsaved Strategy changes"),
                     QObject::tr("Save the current draft before replacing it?"),
                     QMessageBox::NoButton, state.owner};
  auto *save =
      dialog.addButton(QObject::tr("Save Draft"), QMessageBox::AcceptRole);
  auto *discard =
      dialog.addButton(QObject::tr("Discard"), QMessageBox::DestructiveRole);
  dialog.addButton(QObject::tr("Cancel"), QMessageBox::RejectRole);
  dialog.exec();
  if (dialog.clickedButton() == save) {
    return state.owner->saveDraft();
  }
  return dialog.clickedButton() == discard;
}

bool validSource(QString &source, std::string &encoded) {
  source = normalizedSource(std::move(source));
  if (source.contains(QChar::Null)) {
    return false;
  }
  for (qsizetype index = 0; index < source.size(); ++index) {
    if (source[index].isHighSurrogate()) {
      if (index + 1 >= source.size() || !source[index + 1].isLowSurrogate()) {
        return false;
      }
      ++index;
    } else if (source[index].isLowSurrogate()) {
      return false;
    }
  }
  const auto bytes = source.toUtf8();
  if (bytes.isEmpty() ||
      static_cast<std::size_t>(bytes.size()) > maximumStrategySourceBytes) {
    return false;
  }
  encoded = bytes.toStdString();
  return true;
}

} // namespace

StrategyTab::StrategyTab(QWidget *parent)
    : StrategyTab(
          std::filesystem::path{QStandardPaths::writableLocation(
                                    QStandardPaths::AppLocalDataLocation)
                                    .toStdU16String()} /
              "Strategies" / "PythonDraft",
          [](const bindings::PythonStrategyConfiguration &configuration,
             const core::CancellationToken &cancellation) {
            const auto applicationPath = std::filesystem::path{
                QCoreApplication::applicationDirPath().toStdU16String()};
            auto resources = applicationPath / "Resources";
            if (applicationPath.filename() == "MacOS" &&
                applicationPath.parent_path().filename() == "Contents") {
              resources = applicationPath.parent_path() / "Resources";
            } // GCOVR_EXCL_LINE: the compiler emits no executable instruction
              // here.
            const auto bootstrap = resources / "Python" / "worker_bootstrap.py";
            return bindings::validatePythonStrategy(
                configuration,
                bindings::PythonWorkerPaths{
                    .resourcesRoot = resources,
                    .workerBootstrapPath = bootstrap,
                },
                cancellation);
          },
          {}, parent) {}

StrategyTab::StrategyTab(std::filesystem::path draftDirectory,
                         ValidationRunner validationRunner,
                         ConsentProvider consentProvider, QWidget *parent)
    : QWidget(parent), state_{std::make_unique<State>()} {
  state_->owner = this;
  state_->draftDirectory = std::move(draftDirectory);
  state_->validationRunner = std::move(validationRunner);
  state_->consentProvider = std::move(consentProvider);
  buildUi();
  connectUi();
  restoreSavedDraft();
}

void StrategyTab::buildUi() {
  setObjectName("pythonStrategyTab");
  setAccessibleName(tr("Python Script"));
  setStyleSheet(desktopTabStyleSheet());
  auto *pageLayout = std::make_unique<QVBoxLayout>(this).release();
  pageLayout->setContentsMargins(0, 0, 0, 0);
  auto *scrollArea = std::make_unique<QScrollArea>(this).release();
  scrollArea->setObjectName("pythonStrategyScrollArea");
  scrollArea->setWidgetResizable(true);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  auto *content = std::make_unique<QWidget>().release();
  content->setObjectName("pythonStrategyScrollContent");
  auto *root = std::make_unique<QVBoxLayout>(content).release();
  root->setContentsMargins(20, 16, 20, 20);
  root->setSpacing(12);
  pageLayout->addWidget(scrollArea);
  auto *title = std::make_unique<QLabel>(tr("Python Script"), this).release();
  title->setObjectName("pythonStrategyTitleLabel");
  title->setAccessibleName(title->text());
  auto titleFont = title->font();
  titleFont.setPointSize(titleFont.pointSize() + 4);
  titleFont.setWeight(QFont::DemiBold);
  title->setFont(titleFont);
  root->addWidget(title);
  auto *apiGuide =
      std::make_unique<QPushButton>(tr("Python API Guide"), this).release();
  apiGuide->setObjectName("pythonStrategyApiGuideButton");
  root->addWidget(apiGuide, 0, Qt::AlignLeft);
  QObject::connect(apiGuide, &QPushButton::clicked, this, [this] {
    QDialog guide{this};
    guide.setWindowTitle(tr("Python Script API"));
    guide.resize(720, 600);
    auto *layout = std::make_unique<QVBoxLayout>(&guide).release();
    auto *text = std::make_unique<QTextBrowser>(&guide).release();
    text->setObjectName("pythonStrategyApiGuideText");
    text->setAccessibleName(tr("Python Script API guide"));
    text->setHtml(tr(R"GUIDE(
<h2>Quick start</h2>
<p>Edit the SMA starter, select a symbol and date range above the editor, then click
<b>Run</b> in Script. Use <b>Check</b> to validate the script and factory.</p>
<h3>Strategy setup</h3>
<table border="1" cellspacing="0" cellpadding="6" width="100%">
<tr><th>Field or hook</th><th>Purpose</th></tr>
<tr><td><code>STOCKBT_API_VERSION = "1"<br>STOCKBT_TEMPLATE_VERSION = "1.0.0"</code></td><td>Required declarations.</td></tr>
<tr><td><code>create_strategy(params)</code></td><td>Return the strategy object with <code>max_history_bars</code> (1–10,000) and an <code>indicators</code> mapping.</td></tr>
<tr><td><code>on_market(ctx)</code></td><td>Required. Called for each actual market bar. Submit at most one order here.</td></tr>
<tr><td><code>on_start(ctx)<br>on_fill(fill, ctx)<br>on_finish(ctx)</code></td><td>Optional hooks for setup, fill notifications and cleanup. Orders are available only in <code>on_market</code>.</td></tr>
</table>
<h3>API reference</h3>
<table border="1" cellspacing="0" cellpadding="6" width="100%">
<tr><th>Field or example</th><th>Result</th></tr>
<tr><td><code>ctx.symbol<br>ctx.timestamp_utc_ms</code></td><td>Selected symbol and event time in UTC milliseconds.</td></tr>
<tr><td><code>ctx.bar</code></td><td>Current bar with open, high, low, close and volume.</td></tr>
<tr><td><code>ctx.history(ctx.symbol, count=5)</code></td><td>Up to five actual bars, oldest first. Count must fit the history budget. No future data or history in <code>on_start</code>.</td></tr>
<tr><td><code>ctx.portfolio</code></td><td>Read-only cash, equity and positions.</td></tr>
<tr><td><code>stockbt.SMA("fast", period=5)<br>ctx.indicators["fast"]</code></td><td>Register the SMA in the indicators mapping, then read it by name. Returns <code>None</code> until warmed up.</td></tr>
<tr><td><code>ctx.orders.buy_market(ctx.symbol, quantity=1)<br>ctx.orders.close_position(ctx.symbol)</code></td><td>Open or close a long position. Market orders become eligible at the next actual bar open. Use whole shares.</td></tr>
<tr><td><code>print("signal", flush=True)<br>ctx.log.info("signal")</code></td><td>Read captured output in Diagnostics after the worker stops.</td></tr>
</table>
<h3>Limits and files</h3>
<table border="1" cellspacing="0" cellpadding="6" width="100%">
<tr><th>Topic</th><th>What to know</th></tr>
<tr><td>Backtest</td><td>One symbol, hourly bars and long-only market orders.</td></tr>
<tr><td>Imports</td><td>Allowed roots include stockbt, numpy, pandas, math, statistics, decimal, fractions, datetime, zoneinfo, collections, itertools, functools, operator, bisect, heapq, dataclasses, enum, typing, random and json. Dynamic imports are rejected.</td></tr>
<tr><td>Save Draft</td><td>Immediately save the same local recovery draft that the editor autosaves.</td></tr>
<tr><td>Export .py</td><td>Save a separate source file. Put any settings the script needs in its source for portability.</td></tr>
</table>
)GUIDE"));
    layout->addWidget(text);
    auto *buttons =
        std::make_unique<QDialogButtonBox>(QDialogButtonBox::Close, &guide)
            .release();
    QObject::connect(buttons, &QDialogButtonBox::rejected, &guide,
                     &QDialog::reject);
    layout->addWidget(buttons);
    guide.exec();
  });
  auto *workspace = std::make_unique<QWidget>(this).release();
  workspace->setObjectName("pythonStrategyWorkspace");
  workspace->setAccessibleName(tr("Python Script workspace"));
  auto *workspaceLayout = std::make_unique<QVBoxLayout>(workspace).release();
  workspaceLayout->setContentsMargins(0, 0, 0, 0);

  auto *actions = std::make_unique<QWidget>(this).release();
  actions->setObjectName("pythonStrategyActions");
  actions->setAccessibleName(tr("Python Script actions"));
  auto *actionLayout = std::make_unique<QHBoxLayout>(actions).release();
  actionLayout->setContentsMargins(0, 0, 0, 0);
  actionLayout->setSpacing(8);
  auto *fileActions = std::make_unique<QWidget>(actions).release();
  fileActions->setObjectName("pythonStrategyFileActions");
  auto *fileActionLayout = std::make_unique<QHBoxLayout>(fileActions).release();
  fileActionLayout->setContentsMargins(0, 0, 0, 0);
  fileActionLayout->setSpacing(6);
  state_->loadSource =
      std::make_unique<QPushButton>(tr("Load .py"), fileActions).release();
  state_->loadSource->setObjectName("pythonStrategyLoadButton");
  state_->loadSource->setAccessibleName(tr("Load Python source file"));
  state_->exportSource =
      std::make_unique<QPushButton>(tr("Export .py"), fileActions).release();
  state_->exportSource->setObjectName("pythonStrategyExportButton");
  state_->exportSource->setAccessibleName(tr("Export Python source file"));
  state_->exportSource->setToolTip(
      tr("Save the source to a Python file you choose."));
  state_->saveDraft =
      std::make_unique<QPushButton>(tr("Save Draft"), fileActions).release();
  state_->saveDraft->setObjectName("pythonStrategySaveDraftButton");
  state_->saveDraft->setAccessibleName(tr("Save Python Script draft"));
  state_->saveDraft->setToolTip(tr("Save the single local recovery draft. Use "
                                   "Export .py for a separate file."));
  fileActionLayout->addWidget(state_->loadSource);
  fileActionLayout->addWidget(state_->exportSource);
  fileActionLayout->addWidget(state_->saveDraft);

  auto *validationActions = std::make_unique<QWidget>(actions).release();
  validationActions->setObjectName("pythonStrategyValidationActions");
  auto *validationActionLayout =
      std::make_unique<QHBoxLayout>(validationActions).release();
  validationActionLayout->setContentsMargins(0, 0, 0, 0);
  validationActionLayout->setSpacing(6);
  state_->validate =
      std::make_unique<QPushButton>(tr("Check"), validationActions).release();
  state_->validate->setObjectName("pythonStrategyValidateButton");
  state_->validate->setAccessibleName(tr("Validate Python Script"));
  state_->validate->setToolTip(
      tr("Check syntax and strategy contract without running a backtest."));
  state_->validate->setProperty("visualRole", "secondary");
  state_->validate->setMinimumHeight(36);
  state_->cancelValidation =
      std::make_unique<QPushButton>(tr("Cancel"), validationActions).release();
  state_->cancelValidation->setObjectName(
      "pythonStrategyCancelValidationButton");
  state_->cancelValidation->setAccessibleName(
      tr("Cancel Python Script operation"));
  state_->cancelValidation->setEnabled(false);
  state_->cancelValidation->setMinimumHeight(36);
  validationActionLayout->addWidget(state_->validate);
  validationActionLayout->addWidget(state_->cancelValidation);
  state_->useInBacktest =
      std::make_unique<QPushButton>(tr("Use in Backtest"), actions).release();
  state_->useInBacktest->setObjectName("pythonStrategyUseInBacktestButton");
  state_->useInBacktest->setAccessibleName(tr("Use Python draft in Backtest"));
  state_->useInBacktest->setProperty("visualRole", "primary");
  state_->useInBacktest->setMinimumHeight(40);
  actionLayout->addWidget(fileActions);
  actionLayout->addWidget(validationActions);
  actionLayout->addStretch(1);
  actionLayout->addWidget(state_->useInBacktest);
  state_->run = std::make_unique<QPushButton>(tr("Run"), actions).release();
  state_->run->setObjectName("pythonStrategyRunButton");
  state_->run->setAccessibleName(tr("Run Python Script with Backtest data"));
  actionLayout->addWidget(state_->run);
  auto *marketLayout = std::make_unique<QHBoxLayout>().release();
  auto *symbol = std::make_unique<QComboBox>(content).release();
  symbol->setObjectName("pythonStrategySymbolCombo");
  internal::configureSymbolPicker(*symbol);
  auto *start = std::make_unique<QDateEdit>(content).release();
  auto *end = std::make_unique<QDateEdit>(content).release();
  start->setObjectName("pythonStrategyStartDateEdit");
  end->setObjectName("pythonStrategyEndDateEdit");
  for (auto *date : {start, end}) {
    date->setCalendarPopup(true);
    date->setDisplayFormat("yyyy-MM-dd");
  }
  const auto addMarketField = [content, marketLayout](const QString &labelText,
                                                      QWidget *control) {
    auto *label = std::make_unique<QLabel>(labelText, content).release();
    label->setBuddy(control);
    control->setAccessibleName(labelText);
    marketLayout->addWidget(label);
    marketLayout->addWidget(control);
  };
  addMarketField(tr("Symbol"), symbol);
  addMarketField(tr("From"), start);
  addMarketField(tr("Through"), end);
  marketLayout->addStretch();
  root->addLayout(marketLayout);
  root->addWidget(actions);

  state_->editor =
      std::make_unique<internal::PythonSourceEditor>(workspace).release();
  state_->editor->setObjectName("pythonStrategySourceEditor");
  state_->editor->setAccessibleName(tr("Python Script source editor"));
  state_->editor->setMinimumHeight(300);
  state_->editor->setStyleSheet(
      "QPlainTextEdit#pythonStrategySourceEditor {"
      " border: 1px solid palette(mid); border-radius: 8px; padding: 8px; }");
  workspaceLayout->addWidget(state_->editor);
  root->addWidget(workspace, 1);
  scrollArea->setWidget(content);

  auto *statusStrip = std::make_unique<QWidget>(this).release();
  statusStrip->setObjectName("pythonStrategyStatusStrip");
  statusStrip->setAccessibleName(tr("Draft and validation status"));
  auto *statusLayout = std::make_unique<QHBoxLayout>(statusStrip).release();
  statusLayout->setContentsMargins(0, 0, 0, 0);
  statusLayout->setSpacing(16);
  state_->draftStatus =
      std::make_unique<QLabel>(tr("Draft not saved"), statusStrip).release();
  state_->draftStatus->setObjectName("pythonStrategyDraftStatusLabel");
  state_->draftStatus->setAccessibleName(tr("Python Script draft status"));
  state_->draftStatus->setWordWrap(true);

  state_->status = std::make_unique<QLabel>(tr("Ready"), statusStrip).release();
  state_->status->setObjectName("pythonStrategyStatusLabel");
  state_->status->setAccessibleName(tr("Python Script status"));
  state_->status->setWordWrap(true);
  statusLayout->addWidget(state_->draftStatus, 1);
  statusLayout->addWidget(state_->status, 1);
  root->addWidget(statusStrip);
  auto *draftLocation =
      std::make_unique<QLabel>(
          tr("Recovery draft (automatically saved): %1")
              .arg(QString::fromStdString(
                  (state_->draftDirectory / "python-draft.json").string())),
          this)
          .release();
  draftLocation->setObjectName("pythonStrategyDraftLocationLabel");
  draftLocation->setWordWrap(true);
  draftLocation->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                         Qt::TextSelectableByKeyboard);
  root->addWidget(draftLocation);

  state_->diagnosticsDisclosure = std::make_unique<QToolButton>(this).release();
  state_->diagnosticsDisclosure->setObjectName(
      "pythonStrategyDiagnosticsDisclosure");
  state_->diagnosticsDisclosure->setText(tr("Diagnostics"));
  state_->diagnosticsDisclosure->setAccessibleName(
      tr("Show Python Script diagnostics"));
  state_->diagnosticsDisclosure->setCheckable(true);
  state_->diagnosticsDisclosure->setToolButtonStyle(
      Qt::ToolButtonTextBesideIcon);
  state_->diagnosticsDisclosure->setAutoRaise(true);
  state_->diagnosticsDisclosure->setFocusPolicy(Qt::StrongFocus);
  root->addWidget(state_->diagnosticsDisclosure, 0, Qt::AlignLeft);

  state_->diagnostics = std::make_unique<QPlainTextEdit>(this).release();
  state_->diagnostics->setObjectName("pythonStrategyDiagnostics");
  state_->diagnostics->setAccessibleName(tr("Python Script diagnostics"));
  state_->diagnostics->setReadOnly(true);
  state_->diagnostics->setTextInteractionFlags(Qt::TextSelectableByMouse |
                                               Qt::TextSelectableByKeyboard);
  state_->diagnostics->setFocusPolicy(Qt::StrongFocus);
  state_->diagnostics->setMinimumHeight(80);
  state_->diagnostics->setMaximumHeight(150);
  root->addWidget(state_->diagnostics);
  setDiagnosticsText({});

  state_->draftTimer = std::make_unique<QTimer>(this).release();
  state_->draftTimer->setSingleShot(true);
  state_->draftTimer->setInterval(500);
}

void StrategyTab::connectUi() {
  QObject::connect(state_->draftTimer, &QTimer::timeout, this,
                   &StrategyTab::handleDraftTimerTimeout);
  QObject::connect(state_->editor, &QPlainTextEdit::textChanged, this,
                   &StrategyTab::markDraftChanged);
  QObject::connect(state_->saveDraft, &QPushButton::clicked, this,
                   &StrategyTab::handleSaveDraft);
  QObject::connect(state_->loadSource, &QPushButton::clicked, this,
                   &StrategyTab::chooseSourceFile);
  QObject::connect(state_->exportSource, &QPushButton::clicked, this,
                   &StrategyTab::chooseExportSourceFile);
  QObject::connect(state_->validate, &QPushButton::clicked, this,
                   &StrategyTab::beginValidation);
  QObject::connect(state_->cancelValidation, &QPushButton::clicked, this,
                   &StrategyTab::requestValidationCancellation);
  QObject::connect(&state_->validationWatcher,
                   &QFutureWatcher<State::ValidationResult>::finished, this,
                   &StrategyTab::finishValidation);
  QObject::connect(state_->useInBacktest, &QPushButton::clicked, this,
                   &StrategyTab::useDraftInBacktest);
  QObject::connect(state_->run, &QPushButton::clicked, this,
                   &StrategyTab::requestDraftRun);
  QObject::connect(state_->diagnosticsDisclosure, &QToolButton::toggled, this,
                   [this](bool) { updateDiagnosticsVisibility(); });

  QWidget::setTabOrder(state_->loadSource, state_->exportSource);
  QWidget::setTabOrder(state_->exportSource, state_->saveDraft);
  QWidget::setTabOrder(state_->saveDraft, state_->validate);
  QWidget::setTabOrder(state_->validate, state_->cancelValidation);
  QWidget::setTabOrder(state_->cancelValidation, state_->editor);
  QWidget::setTabOrder(state_->editor, state_->useInBacktest);
  QWidget::setTabOrder(state_->useInBacktest, state_->diagnosticsDisclosure);
  QWidget::setTabOrder(state_->diagnosticsDisclosure, state_->diagnostics);
}

void StrategyTab::setDiagnosticsText(const QString &text) {
  state_->diagnostics->setPlainText(text);
  state_->diagnosticsDisclosure->setChecked(false);
  updateDiagnosticsVisibility();
}

void StrategyTab::updateDiagnosticsVisibility() {
  const auto hasDiagnostics = !state_->diagnostics->toPlainText().isEmpty();
  if (!hasDiagnostics && state_->diagnosticsDisclosure->isChecked()) {
    state_->diagnosticsDisclosure->setChecked(false);
  }
  const auto expanded =
      hasDiagnostics && state_->diagnosticsDisclosure->isChecked();
  state_->diagnosticsDisclosure->setArrowType(expanded ? Qt::DownArrow
                                                       : Qt::RightArrow);
  state_->diagnosticsDisclosure->setAccessibleName(
      expanded ? tr("Hide Python Script diagnostics")
               : tr("Show Python Script diagnostics"));
  state_->diagnosticsDisclosure->setAccessibleDescription(
      expanded ? tr("Collapse the diagnostics") : tr("Expand the diagnostics"));
  state_->diagnosticsDisclosure->setVisible(hasDiagnostics);
  state_->diagnostics->setVisible(expanded);
}

void StrategyTab::restoreSavedDraft() {
  const auto currentPath = state_->draftDirectory / "python-draft.json";
  const auto previousPath =
      state_->draftDirectory / "python-draft.previous.json";
  auto draft = readDraft(currentPath);
  auto warning = QString{};
  auto preserveUnrecoverableDrafts = false;
  const auto diskFingerprint = draftDiskFingerprint(currentPath);
  state_->savedDiskFingerprintAvailable = diskFingerprint.ok();
  if (diskFingerprint.ok()) {
    state_->savedDiskFingerprint = diskFingerprint.value();
  } else {
    state_->savedDiskFingerprint.reset();
    warning = tr("The current draft could not be checked; saving is disabled "
                 "until it can be read.");
  }
  if (!draft.has_value()) {
    const auto currentExists = std::filesystem::exists(currentPath);
    draft = readDraft(previousPath);
    if (draft.has_value()) {
      warning = tr("The latest draft was invalid; recovered the previous "
                   "valid generation.");
    } else if (currentExists || std::filesystem::exists(previousPath)) {
      preserveUnrecoverableDrafts = true;
      if (warning.isEmpty()) {
        warning = tr("Saved drafts could not be validated. The source files "
                     "were preserved for diagnosis.");
      }
    }
  }
  state_->loadingDraft = true;
  state_->preserveUnrecoverableDrafts = preserveUnrecoverableDrafts;
  if (draft.has_value()) {
    state_->editor->setPlainText(draft->source);
    state_->restoredDraft = *draft;
    state_->savedFingerprint = fingerprint(*draft);
    state_->draftStatus->setText(tr("Draft restored"));
  } else if (preserveUnrecoverableDrafts) {
    state_->editor->clear();
    state_->savedFingerprint = fingerprint(currentDraft(*state_));
    state_->draftStatus->setText(tr("Draft recovery unavailable"));
  } else {
    state_->editor->setPlainText(QString::fromUtf8(sampleSource));
    state_->savedFingerprint = {};
  }
  state_->loadingDraft = false;
  state_->draftGeneration = 0;
  if (!warning.isEmpty()) {
    state_->draftStatus->setText(warning);
  } else if (draft.has_value()) {
    state_->draftStatus->setText(tr("Draft saved"));
  } else {
    state_->draftStatus->setText(tr("Draft not saved"));
  }
}

void StrategyTab::markDraftChanged() {
  if (state_->loadingDraft) {
    return;
  }
  ++state_->draftGeneration;
  setDiagnosticsText({});
  state_->draftStatus->setText(tr("Draft has unsaved changes"));
  if (!state_->validationWatcher.isRunning()) {
    state_->status->setText(
        tr("Draft changed; validate again to check this version."));
  }
  state_->draftTimer->start();
}

void StrategyTab::handleDraftTimerTimeout() {
  static_cast<void>(autosaveDraft());
}

void StrategyTab::handleSaveDraft() { static_cast<void>(saveDraft()); }

void StrategyTab::chooseSourceFile() {
  const auto path = QFileDialog::getOpenFileName(this, tr("Load Python source"),
                                                 {}, tr("Python files (*.py)"));
  if (!path.isEmpty()) {
    static_cast<void>(loadSourceFile(path.toStdU16String()));
  }
}

void StrategyTab::chooseExportSourceFile() {
  const auto path =
      QFileDialog::getSaveFileName(this, tr("Export Python source"),
                                   "strategy.py", tr("Python files (*.py)"));
  if (!path.isEmpty()) {
    static_cast<void>(exportSourceFile(path.toStdU16String()));
  }
}

void StrategyTab::beginValidation() {
  if (!state_->validationRunner || state_->validationWatcher.isRunning()) {
    state_->status->setText(tr("Managed Python validation is unavailable"));
    return;
  }
  if (state_->restoredDraft.fastPeriod >= state_->restoredDraft.slowPeriod) {
    setDiagnosticsText(
        tr("InvalidStrategyParameters: fast_period must be less than "
           "slow_period."));
    state_->status->setText(
        tr("Parameters are invalid; no worker was started"));
    return;
  }
  auto source = normalizedSource(state_->editor->toPlainText());
  std::string encodedSource;
  if (!validSource(source, encodedSource)) {
    setDiagnosticsText(
        tr("InvalidStrategyEncoding or StrategySourceTooLarge: source must "
           "be valid UTF-8, non-empty, and at most 1 MiB."));
    state_->status->setText(tr("Source is invalid; no worker was started"));
    return;
  }
  const auto parameters = canonicalParametersJson();
  if (parameters.empty()) {
    state_->status->setText(tr("Cannot encode Strategy parameters"));
    return;
  }
  const auto sourceHash = core::sha256(encodedSource);
  const auto consented = state_->consentProvider
                             ? state_->consentProvider(sourceHash)
                             : requestSourceConsent(sourceHash);
  if (!consented) {
    state_->status->setText(tr("Consent was not granted"));
    return;
  }

  state_->validationGeneration = state_->draftGeneration;
  const auto configuration = bindings::PythonStrategyConfiguration{
      .sourceUtf8 = std::move(encodedSource),
      .canonicalParametersJson = parameters,
      .sourceConsentGranted = true,
  };
  state_->validationCancellation = core::CancellationSource{};
  const auto cancellation = state_->validationCancellation.token();
  const auto runner = state_->validationRunner;
  state_->validate->setEnabled(false);
  state_->run->setEnabled(false);
  state_->cancelValidation->setEnabled(true);
  state_->status->setText(tr("Validating in a fresh managed worker…"));
  setDiagnosticsText({});

  state_->validationWatcher.setFuture(QtConcurrent::run(
      runValidationSafely, runner, configuration, cancellation));
}

void StrategyTab::requestValidationCancellation() {
  if (state_->runActive) {
    emit cancelRunRequested();
    state_->cancelValidation->setEnabled(false);
    state_->status->setText(tr("Cancel requested…"));
    return;
  }
  state_->validationCancellation.requestCancellation();
  state_->cancelValidation->setEnabled(false);
  state_->status->setText(tr("Cancel requested…"));
}

void StrategyTab::finishValidation() {
  state_->validate->setEnabled(true);
  state_->run->setEnabled(true);
  state_->cancelValidation->setEnabled(false);
  if (state_->validationGeneration != state_->draftGeneration) {
    state_->status->setText(tr("Draft changed during validation; the "
                               "earlier result was ignored."));
    return;
  }
  const auto result = state_->validationWatcher.result();
  if (!result.ok()) {
    setDiagnosticsText(validationErrorText(result.error()));
    state_->status->setText(result.error().code == core::ErrorCode::cancelled
                                ? tr("Validation canceled")
                                : tr("Validation failed"));
    return;
  }
  state_->status->setText(tr("Strategy is valid for API 1 and template 1.0.0"));
  setDiagnosticsText(tr("No Result was created."));
}

void StrategyTab::useDraftInBacktest() {
  submitDraft(DraftDestination::backtest);
}

void StrategyTab::requestDraftRun() { submitDraft(DraftDestination::run); }

void StrategyTab::submitDraft(const DraftDestination destination) {
  if (state_->restoredDraft.fastPeriod >= state_->restoredDraft.slowPeriod) {
    state_->status->setText(tr("InvalidStrategyParameters: fast_period must "
                               "be less than slow_period"));
    return;
  }
  auto source = normalizedSource(state_->editor->toPlainText());
  std::string encodedSource;
  if (!validSource(source, encodedSource)) {
    state_->status->setText(
        tr("Source must be valid UTF-8, non-empty, and at most 1 MiB"));
    return;
  }
  auto *symbol = findChild<QComboBox *>("pythonStrategySymbolCombo");
  if ((symbol->count() > 0 || !symbol->currentText().trimmed().isEmpty()) &&
      !internal::commitSymbolInput(*symbol)) {
    state_->status->setText(
        tr("Select a symbol available in the data snapshot."));
    return;
  }
  const auto text = QString::fromStdString(encodedSource);
  const auto parameters = QString::fromStdString(canonicalParametersJson());
  if (destination == DraftDestination::run) {
    state_->runGeneration = state_->draftGeneration;
    state_->run->setEnabled(false);
    emit runRequested(text, parameters);
  } else {
    emit useInBacktest(text, parameters);
  }
}

bool StrategyTab::prepareForShutdown() {
  state_->closing = true;
  state_->draftTimer->stop();
  try {
    if (fingerprint(currentDraft(*state_)) == state_->savedFingerprint ||
        autosaveDraft()) {
      return true;
    }
  } catch (...) {
    state_->draftStatus->setText(tr(
        "Draft was not saved because its disk version could not be checked"));
  }

  state_->closing = false;
  state_->draftTimer->start();
  return false;
}

void StrategyTab::discardDraftForShutdown() {
  state_->closing = true;
  state_->discardDraftOnShutdown = true;
  state_->draftTimer->stop();
}

StrategyTab::~StrategyTab() {
  state_->closing = true;
  QObject::disconnect(state_->editor, nullptr, this, nullptr);
  if (state_->discardDraftOnShutdown) {
    return;
  }
  try {
    if (fingerprint(currentDraft(*state_)) != state_->savedFingerprint) {
      if (!autosaveDraft()) {
        qWarning() << "Failed to autosave Python Script draft during shutdown";
      }
    }
  } catch (const std::exception &error) {
    qWarning() << "Failed to autosave Python Script draft during shutdown:"
               << error.what();
  } catch (...) {
    qWarning() << "Failed to autosave Python Script draft during shutdown";
  } // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.
}

bool StrategyTab::autosaveDraft() {
  state_->draftTimer->stop();
  if (fingerprint(currentDraft(*state_)) == state_->savedFingerprint) {
    return true;
  }
  if (state_->preserveUnrecoverableDrafts) {
    state_->draftStatus->setText(
        tr("Draft was not saved because the previous drafts could not be "
           "recovered"));
    return false;
  }
  return saveDraft();
}

bool StrategyTab::saveDraft() {
  state_->draftTimer->stop();
  auto draft = currentDraft(*state_);
  std::string encoded;
  auto source = draft.source;
  if (!validSource(source, encoded) || draft.fastPeriod >= draft.slowPeriod) {
    state_->draftStatus->setText(
        tr("Draft was not saved because its source or parameters are invalid"));
    return false;
  }
  const auto currentPath = state_->draftDirectory / "python-draft.json";
  const auto previousPath =
      state_->draftDirectory / "python-draft.previous.json";
  if (!state_->savedDiskFingerprintAvailable) {
    state_->draftStatus->setText(tr(
        "Draft was not saved because its disk version could not be checked"));
    return false;
  }
  std::error_code directoryError;
  std::filesystem::create_directories(state_->draftDirectory, directoryError);
  if (directoryError) {
    state_->draftStatus->setText(
        tr("Cannot create the local Strategy draft folder"));
    return false;
  }
  QLockFile writeLock{QString::fromStdString(
      (state_->draftDirectory / "python-draft.lock").string())};
  if (!writeLock.tryLock(state_->closing ? draftShutdownLockWaitMilliseconds
                                         : 0)) {
    state_->draftStatus->setText(
        tr("Draft was not saved because another window is saving it; retry "
           "shortly"));
    if (!state_->closing) {
      state_->draftTimer->start();
    }
    return false;
  }
  const auto currentDiskFingerprint = draftDiskFingerprint(currentPath);
  if (!currentDiskFingerprint.ok()) {
    state_->draftStatus->setText(tr(
        "Draft was not saved because its disk version could not be checked"));
    return false;
  }
  if (currentDiskFingerprint.value() != state_->savedDiskFingerprint) {
    state_->draftStatus->setText(
        tr("Draft was not saved because it changed in another window. Your "
           "edits are still here; reopen the current draft before saving."));
    return false;
  }
  if (fingerprint(draft) == state_->savedFingerprint) {
    state_->draftStatus->setText(tr("Draft saved"));
    return true;
  }
  if (const auto previous = readDraft(currentPath); previous.has_value()) {
    if (!writeAtomically(previousPath, draftBytes(*previous))) {
      state_->draftStatus->setText(
          tr("Cannot preserve the previous valid draft"));
      return false;
    }
  }
  const auto bytes = draftBytes(draft);
  if (!writeAtomically(currentPath, bytes)) {
    state_->draftStatus->setText(
        tr("Cannot atomically write the Strategy draft"));
    return false;
  }
  state_->savedFingerprint = fingerprint(draft);
  state_->savedDiskFingerprint = core::sha256(bytes.toStdString());
  state_->savedDiskFingerprintAvailable = true;
  state_->preserveUnrecoverableDrafts = false;
  state_->draftStatus->setText(tr("Draft saved"));
  return true;
}

bool StrategyTab::loadSourceFile(const std::filesystem::path &path) {
  if (path.extension() != ".py") {
    state_->status->setText(tr("Only .py files can be loaded"));
    return false;
  }
  QFile file{QString::fromStdString(path.string())};
  if (!file.open(QIODevice::ReadOnly) ||
      static_cast<std::size_t>(file.size()) > maximumStrategySourceBytes) {
    state_->status->setText(
        tr("Python source file is unavailable or exceeds 1 MiB"));
    return false;
  }
  const auto bytes = file.readAll();
  QStringDecoder decoder{QStringDecoder::Utf8};
  QString source = decoder.decode(bytes);
  if (decoder.hasError()) {
    state_->status->setText(tr("InvalidStrategyEncoding: file is not UTF-8"));
    return false;
  }
  source = normalizedSource(std::move(source));
  if (source.contains(QChar::Null) ||
      static_cast<std::size_t>(source.toUtf8().size()) >
          maximumStrategySourceBytes) {
    state_->status->setText(
        tr("StrategySourceContainsNul or StrategySourceTooLarge"));
    return false;
  }
  if (!confirmBufferReplacement(*state_)) {
    state_->status->setText(tr("Load canceled; current draft is unchanged"));
    return false;
  }
  state_->editor->setPlainText(source);
  setDiagnosticsText({});
  state_->draftStatus->setText(tr("Draft has unsaved changes"));
  state_->status->setText(tr("Loaded Python source; draft will be saved"));
  state_->draftTimer->start();
  return true;
}

bool StrategyTab::exportSourceFile(const std::filesystem::path &path) {
  if (path.extension() != ".py") {
    state_->status->setText(tr("Export path must end in .py"));
    return false;
  }
  auto source = normalizedSource(state_->editor->toPlainText());
  std::string encoded;
  if (!validSource(source, encoded)) {
    state_->status->setText(tr("Source must be valid UTF-8 and at most 1 MiB"));
    return false;
  }
  QSaveFile file{QString::fromStdString(path.string())};
  const auto bytes = QByteArray::fromStdString(encoded);
  if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) {
    file.cancelWriting();
    state_->status->setText(tr("Cannot write Python source file"));
    return false;
  }
  if (!file.commit()) {
    state_->status->setText(tr("Cannot atomically export Python source file"));
    return false;
  }
  state_->status->setText(tr("Source exported as UTF-8 with LF line endings"));
  return true;
}

std::string StrategyTab::sourceUtf8() const {
  return normalizedSource(state_->editor->toPlainText()).toUtf8().toStdString();
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

std::string StrategyTab::canonicalParametersJson() const {
  const nlohmann::json parameters{
      {"fast_period", state_->restoredDraft.fastPeriod},
      {"quantity", state_->restoredDraft.quantity},
      {"slow_period", state_->restoredDraft.slowPeriod},
  };
  const auto canonical = core::serializeCanonicalJson(parameters);
  return canonical.ok() ? canonical.value() : std::string{};
}

void StrategyTab::showRunUpdate(const QString &status, const bool active,
                                const QString &diagnostics) {
  state_->runActive = active;
  state_->run->setEnabled(!active);
  state_->validate->setEnabled(!active);
  state_->cancelValidation->setEnabled(active);
  if (state_->runGeneration != state_->draftGeneration) {
    return;
  }
  state_->status->setText(status);
  setDiagnosticsText(diagnostics);
  if (!diagnostics.isEmpty()) {
    state_->diagnosticsDisclosure->setChecked(true);
  }
}

} // namespace bte::frontend

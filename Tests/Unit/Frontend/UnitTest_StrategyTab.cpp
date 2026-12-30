#include "Bte/Frontend/StrategyTab.h"

#include "PythonWorkerStrategy.h"
#include "WaitUntil.h"

#include <Bte/Core/Bar.h>
#include <Bte/Strategy/Strategy.h>

#include <QAbstractButton>
#include <QApplication>
#include <QByteArray>
#include <QClipboard>
#include <QCoreApplication>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QLockFile>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBrowser>
#include <QTimer>
#include <QToolButton>

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace {

struct AsyncWriterCleanup final {
  std::atomic_bool &release;
  std::future<void> &worker;

  ~AsyncWriterCleanup() {
    release.store(true);
    if (worker.valid()) {
      worker.wait();
    }
  }
};

bool writeSourceFile(const std::filesystem::path &path,
                     const QByteArray &source) {
  QFile file{QString::fromStdString(path.string())};
  return file.open(QIODevice::WriteOnly) &&
         file.write(source) == static_cast<qint64>(source.size());
}

std::pair<std::shared_ptr<bool>, std::unique_ptr<QTimer>>
chooseReplacementButton(const QString &buttonText) {
  const auto clicked = std::make_shared<bool>(false);
  auto timer = std::make_unique<QTimer>();
  timer->setInterval(10);
  const QPointer<QTimer> timerGuard{timer.get()};
  QObject::connect(
      timer.get(), &QTimer::timeout, qApp, [buttonText, clicked, timerGuard] {
        if (timerGuard.isNull()) {
          return;
        }
        auto *dialog =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
        if (dialog == nullptr) {
          return;
        }
        for (auto *button : dialog->buttons()) {
          if (button->text() == buttonText) {
            *clicked = true;
            timerGuard->stop();
            button->click();
            return;
          }
        }
      });
  QTimer::singleShot(5000, timer.get(), [timerGuard] {
    if (timerGuard.isNull() || !timerGuard->isActive()) {
      return;
    }
    timerGuard->stop();
    if (auto *const dialog = QApplication::activeModalWidget();
        dialog != nullptr) {
      dialog->close();
    }
  });
  timer->start();
  return {clicked, std::move(timer)};
}

std::shared_ptr<bool> chooseFileDialogPath(const QString &path) {
  const auto selected = std::make_shared<bool>(false);
  QTimer::singleShot(0, qApp, [path, selected] {
    auto *dialog =
        qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
    if (dialog == nullptr) {
      return;
    }
    dialog->selectFile(path);
    *selected =
        QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
  });
  QTimer::singleShot(5000, qApp, [selected] {
    if (!*selected) {
      if (auto *const dialog = QApplication::activeModalWidget();
          dialog != nullptr) {
        dialog->close();
      }
    }
  });
  return selected;
}

class StrategyTabTest final : public QObject {
  Q_OBJECT

private slots:
  void unchangedAutosavesPreservePreviousDistinctDraft();
  void staleInstanceCannotOverwriteNewerDraftAndKeepsLocalEdits();
  void concurrentWriterLockPreventsDraftRotation();
  void shutdownWaitsForConcurrentWriterBeforeAutosave();
  void shutdownLockTimeoutPreservesExistingDraft();
  void autosaveFailureDoesNotOverwriteValidationFailure();
  void initTestCase();
  void exposesSampleAndPersistsRecoverableDrafts();
  void unchangedDraftCanBeSavedWithoutRewritingIt();
  void draftSaveStatusStaysSeparateFromValidationStatus();
  void draftSaveFailureDoesNotReplaceValidationResult();
  void compactAndWideViewportsKeepStrategyEditorReachable();
  void workspaceRegionsHaveAccessibleNames();
  void invalidDraftsRemainUntouchedAndFallBackToEmptyEditor();
  void oversizedDraftCannotBeFingerprintRead();
  void restoresLegacyDraftsWithNormalizedLineEndings();
  void saveDraftButtonReportsInvalidSource();
  void importsUtf8NormalizesLineEndingsAndRejectsInvalidFiles();
  void fileDialogButtonsLoadAndExportPythonSource();
  void acceptsSourceAtTheOneMiBLimit();
  void restoresOneMiBSourceAfterJsonEscaping();
  void autosavesAfterFiveHundredMillisecondsOfIdle();
  void autosaveDoesNotOverwritePendingValidationStatus();
  void autosaveDoesNotOverwriteValidationFailure();
  void invalidDraftAutosaveDoesNotOverwriteOperationStatus();
  void draftWriteFailureDoesNotReplaceValidationStatus();
  void savesDirtyDraftBeforeLoadingReplacementWhenRequested();
  void discardsDirtyDraftBeforeLoadingReplacementWhenRequested();
  void keepsDirtyDraftWhenReplacementIsCanceled();
  void validatesWithFrozenParametersAndConsent();
  void rejectsInvalidDraftsBeforeValidationOrHandoff();
  void asksForConsentBeforeValidatingTrustedSource();
  void reportsValidationWorkerFailures();
  void explainsWhenManagedValidationIsUnavailable();
  void usesDefaultManagedValidationRunnerFromApplicationResources();
  void cancellationReachesTheValidationWorker();
  void cannotSaveDraftWhenItsDestinationIsUnavailable();
  void reportsWhenTheDraftPathCannotBeInspected();
  void autosaveReportsWhenItsDraftDirectoryIsUnavailable();
  void preservesCurrentDraftWhenItsRecoveryCopyCannotBeWritten();
  void ignoresValidationForAnEditedDraft();
  void useInBacktestEmitsTheCurrentSourceAndParameters();
  void runRequestsExecutionOfCurrentSource();
  void ignoresRunOutputAfterDraftChanges();
  void cancelRequestsActiveStrategyRunCancellation();
  void apiGuideIsAvailableFromEditor();
  void exportsNormalizedUtf8SourceAtomically();
  void reportsWhenThePythonExportDestinationCannotBeWritten();
  void rejectsUnpairedSurrogatesBeforeValidationOrExport();
  void strategyWorkspaceReflowsAtResponsiveThreshold();
  void diagnosticsDisclosureIsHiddenWhenEmptyAndKeyboardOperableWhenPresent();
  void strategyActionsRemainReachableAtSupportedSizes();
  void builtInSampleHandlesIncompleteHistoryAndEmitsValidOrder();
  void preservesUnrecoverableDraftsWhenTheTabCloses();
};

void StrategyTabTest::initTestCase() {
  QStandardPaths::setTestModeEnabled(true);
  QCoreApplication::setOrganizationName("StockBackTestSystemTests");
  QCoreApplication::setApplicationName("StrategyTabTests");
  QSettings::setDefaultFormat(QSettings::IniFormat);
  QSettings::setPath(
      QSettings::IniFormat, QSettings::UserScope,
      QStandardPaths::writableLocation(QStandardPaths::TempLocation));
}

void StrategyTabTest::exposesSampleAndPersistsRecoverableDrafts() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto path = std::filesystem::path{directory.path().toStdString()};
  {
    bte::frontend::StrategyTab tab{path, {}};
    QVERIFY(tab.findChild<QLabel *>("pythonStrategyDescriptionLabel") ==
            nullptr);
    auto *location =
        tab.findChild<QLabel *>("pythonStrategyDraftLocationLabel");
    QVERIFY(location != nullptr);
    QVERIFY(location->text().contains(
        QString::fromStdString((path / "python-draft.json").string())));
    QCOMPARE(
        tab.findChild<QPushButton *>("pythonStrategyValidateButton")->text(),
        QString{"Check"});
    const auto *editor =
        tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    QVERIFY(editor != nullptr);
    QVERIFY(editor->toPlainText().contains("def create_strategy(params):"));
    QVERIFY(tab.saveDraft());
    auto *mutableEditor =
        tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    mutableEditor->setPlainText("first generation = True\n");
    QVERIFY(tab.saveDraft());
    mutableEditor->setPlainText("second generation = True\n");
    QVERIFY(tab.saveDraft());
    QFile current{
        QString::fromStdString((path / "python-draft.json").string())};
    QVERIFY(current.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(current.write("{broken"), qint64{7});
  }

  bte::frontend::StrategyTab recovered{path, {}};
  const auto *editor =
      recovered.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  QCOMPARE(editor->toPlainText(), QString{"first generation = True\n"});
  QVERIFY(recovered.findChild<QLabel *>("pythonStrategyDraftStatusLabel")
              ->text()
              .contains("recovered the previous valid generation"));
  QFile oversizedNumber{
      QString::fromStdString((path / "python-draft.json").string())};
  QVERIFY(oversizedNumber.open(QIODevice::WriteOnly | QIODevice::Truncate));
  constexpr auto invalidDraft =
      R"({"fastPeriod":9223372036854775808,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":"too large"})";
  QCOMPARE(oversizedNumber.write(invalidDraft),
           static_cast<qint64>(std::char_traits<char>::length(invalidDraft)));
  oversizedNumber.close();
  bte::frontend::StrategyTab overflowRecovered{path, {}};
  QCOMPARE(overflowRecovered.sourceUtf8(),
           std::string{"first generation = True\n"});
}

void StrategyTabTest::unchangedDraftCanBeSavedWithoutRewritingIt() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{draftDirectory, {}};

  QVERIFY(tab.saveDraft());
  const auto draftPath = draftDirectory / "python-draft.json";
  const auto savedTime = std::filesystem::last_write_time(draftPath);
  QVERIFY(tab.saveDraft());
  QCOMPARE(std::filesystem::last_write_time(draftPath), savedTime);
}

void StrategyTabTest::draftSaveStatusStaysSeparateFromValidationStatus() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{draftDirectory, {}};
  auto *const status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *const draftStatus =
      tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  auto *const editor =
      tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(status && draftStatus && editor);

  QCOMPARE(status->text(), QString{"Ready"});
  QVERIFY(tab.saveDraft());
  QCOMPARE(status->text(), QString{"Ready"});
  QCOMPARE(draftStatus->text(), QString{"Draft saved"});

  editor->setPlainText(editor->toPlainText() + "\n# Updated draft\n");
  QCOMPARE(status->text(),
           QString{"Draft changed; validate again to check this version."});
  QVERIFY(
      bte::test::waitUntil([&] { return draftStatus->text() == "Draft saved"; },
                           std::chrono::milliseconds{2000}));
  QCOMPARE(status->text(),
           QString{"Draft changed; validate again to check this version."});
}

void StrategyTabTest::draftSaveFailureDoesNotReplaceValidationResult() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{
      draftDirectory,
      [](const bte::bindings::PythonStrategyConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::internal, "validation diagnostic")};
      },
      [](const std::string &) { return true; }};
  auto *const status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *const draftStatus =
      tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  auto *const validate =
      tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  QVERIFY(status && draftStatus && validate);

  validate->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "Validation failed"; }));

  QLockFile otherWindowLock{
      QString::fromStdString((draftDirectory / "python-draft.lock").string())};
  QVERIFY(otherWindowLock.tryLock(0));
  QVERIFY(!tab.saveDraft());
  QCOMPARE(status->text(), QString{"Validation failed"});
  QVERIFY(draftStatus->text().contains("another window is saving"));
}

void StrategyTabTest::compactAndWideViewportsKeepStrategyEditorReachable() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  tab.resize(1024, 768);
  tab.show();
  QVERIFY(QTest::qWaitForWindowExposed(&tab));

  auto *scroll = tab.findChild<QScrollArea *>("pythonStrategyScrollArea");
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(scroll && editor && diagnostics);
  QVERIFY(!diagnostics->isVisible());

  for (const auto &size :
       {QSize{1024, 768}, QSize{1200, 800}, QSize{1440, 900}}) {
    tab.resize(size);
    QCoreApplication::processEvents();
    QCOMPARE(scroll->horizontalScrollBar()->maximum(), 0);
    for (const auto *name :
         {"pythonStrategyLoadButton", "pythonStrategyExportButton",
          "pythonStrategySaveDraftButton", "pythonStrategyValidateButton",
          "pythonStrategyUseInBacktestButton", "pythonStrategySourceEditor"}) {
      auto *control = tab.findChild<QWidget *>(name);
      QVERIFY2(control != nullptr, name);
      scroll->ensureWidgetVisible(control);
      QCoreApplication::processEvents();
      const auto position = control->mapTo(scroll->viewport(), QPoint{});
      QVERIFY2(position.x() >= 0 && position.x() + control->width() <=
                                        scroll->viewport()->width(),
               name);
      QVERIFY(scroll->viewport()->rect().intersects(
          QRect{position, control->size()}));
      QVERIFY(control->focusPolicy() != Qt::NoFocus);
    }
  }
}

void StrategyTabTest::workspaceRegionsHaveAccessibleNames() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};

  const auto regions = std::array{
      std::pair{"pythonStrategyActions", "Python Script actions"},
      std::pair{"pythonStrategyWorkspace", "Python Script workspace"},
      std::pair{"pythonStrategyStatusStrip", "Draft and validation status"},
  };
  for (const auto &[objectName, accessibleName] : regions) {
    auto *region = tab.findChild<QWidget *>(objectName);
    QVERIFY2(region != nullptr, objectName);
    QCOMPARE(region->accessibleName(), QString::fromUtf8(accessibleName));
  }
}

void StrategyTabTest::invalidDraftsRemainUntouchedAndFallBackToEmptyEditor() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto validSourcePrefix =
      R"({"fastPeriod":5,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":")";
  const auto validSourceSuffix = R"("})";
  const auto oversizedSource =
      validSourcePrefix + std::string(1024 * 1024 + 1, 'x') + validSourceSuffix;
  const std::array invalidDrafts{
      QByteArray{
          R"({"fastPeriod":5,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":""})"},
      QByteArray{
          R"({"fastPeriod":5,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":"\u0000"})"},
      QByteArray::fromStdString(oversizedSource),
      QByteArray{
          R"({"fastPeriod":5,"quantity":0,"schemaVersion":1,"slowPeriod":20,"source":"valid"})"},
      QByteArray{
          R"({"fastPeriod":20,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":"valid"})"},
      QByteArray{
          R"({"fastPeriod":-1,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":"valid"})"},
      QByteArray{
          R"({"fastPeriod":5,"quantity":1,"schemaVersion":1,"slowPeriod":-1,"source":"valid"})"},
      QByteArray{
          R"({"fastPeriod":5,"quantity":-1,"schemaVersion":1,"slowPeriod":20,"source":"valid"})"},
  };

  for (std::size_t index = 0; index < invalidDrafts.size(); ++index) {
    const auto caseDirectory = root / std::to_string(index);
    QVERIFY(std::filesystem::create_directories(caseDirectory));
    const auto currentPath = caseDirectory / "python-draft.json";
    QVERIFY(writeSourceFile(currentPath, invalidDrafts[index]));

    bte::frontend::StrategyTab recovered{caseDirectory, {}};

    QCOMPARE(recovered.sourceUtf8(), std::string{});
    QVERIFY(recovered.findChild<QLabel *>("pythonStrategyDraftStatusLabel")
                ->text()
                .contains("preserved for diagnosis"));
    QFile preserved{QString::fromStdString(currentPath.string())};
    QVERIFY(preserved.open(QIODevice::ReadOnly));
    QCOMPARE(preserved.readAll(), invalidDrafts[index]);
  }
}

void StrategyTabTest::oversizedDraftCannotBeFingerprintRead() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  const auto currentPath = draftDirectory / "python-draft.json";
  constexpr auto maximumDraftBytes = 6U * 1024U * 1024U + 1024U;
  const auto validDraft = QByteArray{
      R"({"fastPeriod":5,"quantity":1,"schemaVersion":1,"slowPeriod":20,"source":"boundary"})"};
  auto boundaryBytes = validDraft;
  boundaryBytes.append(QByteArray{
      static_cast<qsizetype>(maximumDraftBytes) - boundaryBytes.size(), ' '});
  const auto boundaryDirectory = draftDirectory / "boundary";
  QVERIFY(std::filesystem::create_directories(boundaryDirectory));
  const auto boundaryPath = boundaryDirectory / "python-draft.json";
  QVERIFY(writeSourceFile(boundaryPath, boundaryBytes));
  {
    bte::frontend::StrategyTab boundaryTab{boundaryDirectory, {}};
    const auto *boundaryEditor =
        boundaryTab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    QVERIFY(boundaryEditor != nullptr);
    QCOMPARE(boundaryEditor->toPlainText(), QString{"boundary"});
    QCOMPARE(std::filesystem::file_size(boundaryPath),
             static_cast<std::uintmax_t>(maximumDraftBytes));
  }

  const auto oversizedBytes = static_cast<qint64>(maximumDraftBytes) + 1;
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::WriteOnly));
  QVERIFY(current.resize(oversizedBytes));
  current.close();

  bte::frontend::StrategyTab tab{draftDirectory, {}};
  const auto *editor =
      tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  const auto *draftStatus =
      tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(draftStatus != nullptr);
  QVERIFY(editor->toPlainText().isEmpty());
  QVERIFY(draftStatus->text().contains("current draft could not be checked"));
  QCOMPARE(std::filesystem::file_size(currentPath),
           static_cast<std::uintmax_t>(oversizedBytes));
}

void StrategyTabTest::restoresLegacyDraftsWithNormalizedLineEndings() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto draftPath = root / "python-draft.json";
  const QByteArray legacyDraft{
      R"({"fastPeriod":7,"quantity":42,"schemaVersion":1,"slowPeriod":13,"source":"first\r\nsecond\r"})"};
  QVERIFY(writeSourceFile(draftPath, legacyDraft));

  bte::frontend::StrategyTab tab{root, {}};

  QCOMPARE(tab.sourceUtf8(), std::string{"first\nsecond\n"});
  QCOMPARE(tab.canonicalParametersJson(),
           std::string{R"({"fast_period":7,"quantity":42,"slow_period":13})"});
}

void StrategyTabTest::saveDraftButtonReportsInvalidSource() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts =
      std::filesystem::path{directory.path().toStdString()} / "drafts";
  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *save = tab.findChild<QPushButton *>("pythonStrategySaveDraftButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(draftStatus != nullptr);
  QVERIFY(tab.saveDraft());

  QFile original{
      QString::fromStdString((drafts / "python-draft.json").string())};
  QVERIFY(original.open(QIODevice::ReadOnly));
  const auto originalContents = original.readAll();
  original.close();

  editor->clear();
  QTest::mouseClick(save, Qt::LeftButton);

  QCOMPARE(status->text(),
           QString{"Draft changed; validate again to check this version."});
  QCOMPARE(draftStatus->text(),
           QString{"Draft was not saved because its source or parameters are "
                   "invalid"});
  QFile preserved{
      QString::fromStdString((drafts / "python-draft.json").string())};
  QVERIFY(preserved.open(QIODevice::ReadOnly));
  QCOMPARE(preserved.readAll(), originalContents);
}

void StrategyTabTest::importsUtf8NormalizesLineEndingsAndRejectsInvalidFiles() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto path = std::filesystem::path{directory.path().toStdString()};
  const auto sourcePath = path / "sample.py";
  QFile source{QString::fromStdString(sourcePath.string())};
  QVERIFY(source.open(QIODevice::WriteOnly));
  const QByteArray valid{"\xef\xbb\xbfx=1\r\n", 8};
  QCOMPARE(source.write(valid), static_cast<qint64>(valid.size()));
  source.close();

  bte::frontend::StrategyTab tab{path / "drafts", {}};
  QVERIFY(tab.saveDraft());
  QVERIFY(tab.loadSourceFile(sourcePath));
  QCOMPARE(QString::fromStdString(tab.sourceUtf8()), QString{"x=1\n"});
  QVERIFY(tab.saveDraft());

  const auto invalidPath = path / "invalid.py";
  QFile invalid{QString::fromStdString(invalidPath.string())};
  QVERIFY(invalid.open(QIODevice::WriteOnly));
  QCOMPARE(invalid.write(QByteArray::fromHex("fffe")), qint64{2});
  invalid.close();
  QVERIFY(!tab.loadSourceFile(invalidPath));
  QCOMPARE(QString::fromStdString(tab.sourceUtf8()), QString{"x=1\n"});

  const auto oversizedPath = path / "oversized.py";
  QFile oversized{QString::fromStdString(oversizedPath.string())};
  QVERIFY(oversized.open(QIODevice::WriteOnly));
  QCOMPARE(oversized.write(QByteArray(1024 * 1024 + 1, 'x')),
           qint64{1024 * 1024 + 1});
  oversized.close();
  QVERIFY(!tab.loadSourceFile(oversizedPath));
  QCOMPARE(QString::fromStdString(tab.sourceUtf8()), QString{"x=1\n"});

  const auto nulPath = path / "nul.py";
  QVERIFY(writeSourceFile(nulPath, QByteArray{"x\0y", 3}));
  QVERIFY(!tab.loadSourceFile(nulPath));
  QVERIFY(tab.findChild<QLabel *>("pythonStrategyStatusLabel")
              ->text()
              .contains("StrategySourceContainsNul"));
  QCOMPARE(QString::fromStdString(tab.sourceUtf8()), QString{"x=1\n"});

  const auto unsupportedPath = path / "strategy.txt";
  QVERIFY(writeSourceFile(unsupportedPath, QByteArray{"ignored\n"}));
  QVERIFY(!tab.loadSourceFile(unsupportedPath));
  QVERIFY(tab.findChild<QLabel *>("pythonStrategyStatusLabel")
              ->text()
              .contains("Only .py files can be loaded"));
}

void StrategyTabTest::fileDialogButtonsLoadAndExportPythonSource() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto sourcePath = root / "loaded.py";
  const auto exportPath = root / "exported.py";
  QVERIFY(writeSourceFile(sourcePath, QByteArray{"# loaded through UI\r\n"}));

  bte::frontend::StrategyTab tab{root / "drafts", {}};
  QVERIFY(tab.saveDraft());
  auto *load = tab.findChild<QPushButton *>("pythonStrategyLoadButton");
  auto *exportSource =
      tab.findChild<QPushButton *>("pythonStrategyExportButton");
  QVERIFY(load != nullptr);
  QVERIFY(exportSource != nullptr);

  const auto loadSelection =
      chooseFileDialogPath(QString::fromStdString(sourcePath.string()));
  QTest::mouseClick(load, Qt::LeftButton);
  QVERIFY(*loadSelection);
  QCOMPARE(tab.sourceUtf8(), std::string{"# loaded through UI\n"});

  const auto exportSelection =
      chooseFileDialogPath(QString::fromStdString(exportPath.string()));
  QTest::mouseClick(exportSource, Qt::LeftButton);
  QVERIFY(*exportSelection);
  QFile exported{QString::fromStdString(exportPath.string())};
  QVERIFY(exported.open(QIODevice::ReadOnly));
  QCOMPARE(exported.readAll(), QByteArray{"# loaded through UI\n"});
}

void StrategyTabTest::acceptsSourceAtTheOneMiBLimit() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto sourcePath = root / "boundary.py";
  const auto expectedSource = QByteArray(1024 * 1024, '#');
  QFile source{QString::fromStdString(sourcePath.string())};
  QVERIFY(source.open(QIODevice::WriteOnly));
  QCOMPARE(source.write(expectedSource),
           static_cast<qint64>(expectedSource.size()));
  source.close();

  bte::frontend::StrategyTab tab{root / "drafts", {}};
  QVERIFY(tab.saveDraft());
  QVERIFY(tab.loadSourceFile(sourcePath));
  QCOMPARE(QString::fromStdString(tab.sourceUtf8()),
           QString::fromUtf8(expectedSource));
  QCOMPARE(tab.sourceUtf8().size(), std::size_t{1024 * 1024});
}

void StrategyTabTest::restoresOneMiBSourceAfterJsonEscaping() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const std::string expectedSource(1024 * 1024, '\t');
  {
    bte::frontend::StrategyTab tab{root, {}};
    auto *editor =
        tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    QVERIFY(editor != nullptr);
    editor->setPlainText(QString::fromStdString(expectedSource));
    QCOMPARE(tab.sourceUtf8().size(), std::size_t{1024 * 1024});
    QVERIFY(tab.saveDraft());
  }

  bte::frontend::StrategyTab recovered{root, {}};
  QCOMPARE(recovered.sourceUtf8(), expectedSource);
}

void StrategyTabTest::autosavesAfterFiveHundredMillisecondsOfIdle() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts =
      std::filesystem::path{directory.path().toStdString()} / "drafts";
  const auto draftPath = drafts / "python-draft.json";
  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);

  editor->setPlainText("first idle generation = True\n");
  QTest::qWait(350);
  editor->setPlainText("second idle generation = True\n");
  QTest::qWait(350);
  QVERIFY(!std::filesystem::exists(draftPath));
  QVERIFY(bte::test::waitUntil(
      [&draftPath] { return std::filesystem::exists(draftPath); },
      std::chrono::milliseconds{1500}));

  QFile draft{QString::fromStdString(draftPath.string())};
  QVERIFY(draft.open(QIODevice::ReadOnly));
  const auto saved = QString::fromUtf8(draft.readAll());
  QVERIFY(saved.contains("second idle generation = True"));
  QVERIFY(!saved.contains("first idle generation = True"));
}

void StrategyTabTest::autosaveDoesNotOverwritePendingValidationStatus() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_bool started = false;
  std::atomic_bool observedCancellation = false;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [&started, &observedCancellation](
          const bte::bindings::PythonStrategyConfiguration &,
          const bte::core::CancellationToken &cancellation) {
        started.store(true);
        while (!cancellation.isCancellationRequested()) {
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        observedCancellation.store(true);
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::cancelled, "validation canceled")};
      },
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *cancel =
      tab.findChild<QPushButton *>("pythonStrategyCancelValidationButton");
  auto *operationStatus = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(operationStatus != nullptr);
  QVERIFY(draftStatus != nullptr);

  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); },
                               std::chrono::milliseconds{5000}));
  QVERIFY(operationStatus->text().contains("Validating"));
  QVERIFY(bte::test::waitUntil(
      [draftStatus] { return draftStatus->text() == "Draft saved"; },
      std::chrono::milliseconds{2000}));
  const auto pendingStatusSurvivedAutosave =
      operationStatus->text().contains("Validating");

  QTest::mouseClick(cancel, Qt::LeftButton);
  QCOMPARE(operationStatus->text(), QString{"Cancel requested…"});
  QVERIFY(bte::test::waitUntil(
      [&observedCancellation, validate] {
        return observedCancellation.load() && validate->isEnabled();
      },
      std::chrono::milliseconds{5000}));
  QVERIFY(pendingStatusSurvivedAutosave);
  QCOMPARE(draftStatus->text(), QString{"Draft saved"});
}

void StrategyTabTest::autosaveDoesNotOverwriteValidationFailure() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [](const bte::bindings::PythonStrategyConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::invalidArgument, "strategy rejected")};
      },
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *operationStatus = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(operationStatus != nullptr);
  QVERIFY(draftStatus != nullptr);

  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [operationStatus] {
        return operationStatus->text() == "Validation failed";
      },
      std::chrono::milliseconds{5000}));
  QVERIFY(tab.autosaveDraft());

  QCOMPARE(operationStatus->text(), QString{"Validation failed"});
  QCOMPARE(draftStatus->text(), QString{"Draft saved"});
}

void StrategyTabTest::invalidDraftAutosaveDoesNotOverwriteOperationStatus() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *operationStatus = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(operationStatus != nullptr);
  QVERIFY(draftStatus != nullptr);
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")->clear();
  const auto expectedOperationStatus =
      QString{"Draft changed; validate again to check this version."};
  QCOMPARE(operationStatus->text(), expectedOperationStatus);
  QVERIFY(bte::test::waitUntil(
      [draftStatus] {
        return draftStatus->text().contains("not saved", Qt::CaseInsensitive);
      },
      std::chrono::milliseconds{2000}));

  QCOMPARE(operationStatus->text(), expectedOperationStatus);
}

void StrategyTabTest::draftWriteFailureDoesNotReplaceValidationStatus() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto draftDirectory = root / "drafts";
  QVERIFY(std::filesystem::create_directories(draftDirectory));
  QVERIFY(
      std::filesystem::create_directory(draftDirectory / "python-draft.json"));
  bte::frontend::StrategyTab tab{
      draftDirectory,
      [](const bte::bindings::PythonStrategyConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::invalidArgument, "strategy rejected")};
      },
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *operationStatus = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(operationStatus != nullptr);
  QVERIFY(draftStatus != nullptr);

  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [operationStatus] {
        return operationStatus->text() == "Validation failed";
      },
      std::chrono::milliseconds{5000}));

  QVERIFY(!tab.saveDraft());
  QCOMPARE(operationStatus->text(), QString{"Validation failed"});
  QVERIFY(draftStatus->text().contains("disk version could not be checked"));
}

void StrategyTabTest::savesDirtyDraftBeforeLoadingReplacementWhenRequested() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto drafts = root / "drafts";
  const auto replacementPath = root / "replacement.py";
  QVERIFY(writeSourceFile(replacementPath, QByteArray{"# replacement\n"}));

  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  editor->setPlainText("saved generation = True\n");
  QVERIFY(tab.saveDraft());
  editor->setPlainText("unsaved generation = True\n");

  auto [clicked, clickTimer] = chooseReplacementButton("Save Draft");
  QVERIFY(tab.loadSourceFile(replacementPath));
  clickTimer.reset();
  QVERIFY(*clicked);
  QCOMPARE(tab.sourceUtf8(), std::string{"# replacement\n"});
  QVERIFY(tab.autosaveDraft());

  QFile previous{
      QString::fromStdString((drafts / "python-draft.previous.json").string())};
  QVERIFY(previous.open(QIODevice::ReadOnly));
  QVERIFY(QString::fromUtf8(previous.readAll())
              .contains("unsaved generation = True"));
}

void StrategyTabTest::
    discardsDirtyDraftBeforeLoadingReplacementWhenRequested() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto drafts = root / "drafts";
  const auto replacementPath = root / "replacement.py";
  QVERIFY(writeSourceFile(replacementPath, QByteArray{"# replacement\n"}));

  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  editor->setPlainText("saved generation = True\n");
  QVERIFY(tab.saveDraft());
  editor->setPlainText("discarded generation = True\n");

  auto [clicked, clickTimer] = chooseReplacementButton("Discard");
  QVERIFY(tab.loadSourceFile(replacementPath));
  clickTimer.reset();
  QVERIFY(*clicked);
  QCOMPARE(tab.sourceUtf8(), std::string{"# replacement\n"});
  QVERIFY(tab.autosaveDraft());

  QFile current{
      QString::fromStdString((drafts / "python-draft.json").string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto saved = QString::fromUtf8(current.readAll());
  QVERIFY(saved.contains("# replacement"));
  QVERIFY(!saved.contains("discarded generation = True"));
}

void StrategyTabTest::keepsDirtyDraftWhenReplacementIsCanceled() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto drafts = root / "drafts";
  const auto replacementPath = root / "replacement.py";
  QVERIFY(writeSourceFile(replacementPath, QByteArray{"# replacement\n"}));

  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  editor->setPlainText("saved generation = True\n");
  QVERIFY(tab.saveDraft());
  editor->setPlainText("unsaved generation = True\n");

  auto [clicked, clickTimer] = chooseReplacementButton("Cancel");
  QVERIFY(!tab.loadSourceFile(replacementPath));
  clickTimer.reset();
  QVERIFY(*clicked);
  QCOMPARE(tab.sourceUtf8(), std::string{"unsaved generation = True\n"});
}

void StrategyTabTest::validatesWithFrozenParametersAndConsent() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int calls = 0;
  auto runner =
      [&calls](const bte::bindings::PythonStrategyConfiguration &config,
               const bte::core::CancellationToken &cancellation) {
        ++calls;
        if (cancellation.isCancellationRequested() ||
            config.sourceUtf8 !=
                "def create_strategy(params):\n    return None\n" ||
            config.canonicalParametersJson !=
                "{\"fast_period\":5,\"quantity\":1,\"slow_period\":20}" ||
            !config.sourceConsentGranted) {
          return bte::core::Result<void>{
              bte::core::makeError(bte::core::ErrorCode::invalidArgument,
                                   "frozen configuration differs")};
        }
        return bte::core::Result<void>{};
      };
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, runner,
      [](const std::string &) { return true; }};
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("def create_strategy(params):\n    return None\n");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  QVERIFY(validate != nullptr);
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&tab] {
        return tab.findChild<QLabel *>("pythonStrategyStatusLabel")
            ->text()
            .contains("Strategy is valid");
      },
      std::chrono::milliseconds{5000}));
  QCOMPARE(calls.load(), 1);
}

void StrategyTabTest::rejectsInvalidDraftsBeforeValidationOrHandoff() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int validationCalls = 0;
  std::atomic_int consentCalls = 0;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [&validationCalls](const bte::bindings::PythonStrategyConfiguration &,
                         const bte::core::CancellationToken &) {
        ++validationCalls;
        return bte::core::Result<void>{};
      },
      [&consentCalls](const std::string &) {
        ++consentCalls;
        return false;
      }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *use = tab.findChild<QPushButton *>("pythonStrategyUseInBacktestButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(use != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);
  QSignalSpy handoff{&tab, &bte::frontend::StrategyTab::useInBacktest};

  editor->setPlainText("def create_strategy(params):\n    return None\n");
  editor->clear();
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(status->text().contains("Source is invalid"));
  QVERIFY(diagnostics->toPlainText().contains("valid UTF-8, non-empty"));
  QTest::mouseClick(use, Qt::LeftButton);
  QVERIFY(status->text().contains("Source must be valid UTF-8, non-empty"));
  QCOMPARE(handoff.size(), 0);

  editor->setPlainText(QString(1024 * 1024 + 1, QChar{u'x'}));
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(status->text().contains("Source is invalid"));
  QTest::mouseClick(use, Qt::LeftButton);
  QVERIFY(status->text().contains("at most 1 MiB"));
  QCOMPARE(handoff.size(), 0);

  auto malformedUtf16 = QString{"# malformed source: "};
  malformedUtf16.append(QChar{char16_t{0xd800}});
  malformedUtf16.append("\ndef create_strategy(params):\n    return None\n");
  editor->setPlainText(malformedUtf16);
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(status->text().contains("Source is invalid"));
  QTest::mouseClick(use, Qt::LeftButton);
  QVERIFY(status->text().contains("Source must be valid UTF-8, non-empty"));
  QCOMPARE(handoff.size(), 0);

  auto orphanedLowSurrogate = QString{"# malformed source: "};
  orphanedLowSurrogate.append(QChar{char16_t{0xdc00}});
  orphanedLowSurrogate.append(
      "\ndef create_strategy(params):\n    return None\n");
  editor->setPlainText(orphanedLowSurrogate);
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(status->text().contains("Source is invalid"));
  QTest::mouseClick(use, Qt::LeftButton);
  QVERIFY(status->text().contains("Source must be valid UTF-8, non-empty"));
  QCOMPARE(handoff.size(), 0);
  QCOMPARE(consentCalls.load(), 0);
  QCOMPARE(validationCalls.load(), 0);

  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(status->text().contains("Consent was not granted"));
  QCOMPARE(consentCalls.load(), 1);
  QCOMPARE(validationCalls.load(), 0);
  QCOMPARE(handoff.size(), 0);
}

void StrategyTabTest::asksForConsentBeforeValidatingTrustedSource() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int validationCalls = 0;
  auto promptCount = std::make_shared<int>(0);
  auto informativeText = std::make_shared<QString>();
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [&validationCalls](const bte::bindings::PythonStrategyConfiguration &,
                         const bte::core::CancellationToken &) {
        ++validationCalls;
        return bte::core::Result<void>{};
      }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);
  const auto source =
      QString{
          "# consent test %1\ndef create_strategy(params):\n    return None\n"}
          .arg(directory.path());
  editor->setPlainText(source);

  const auto scheduleConsentChoice = [promptCount, informativeText](
                                         const QString &buttonText) {
    auto timer = std::make_unique<QTimer>();
    timer->setInterval(10);
    const QPointer<QTimer> timerGuard{timer.get()};
    QObject::connect(timer.get(), &QTimer::timeout, qApp,
                     [buttonText, promptCount, informativeText, timerGuard] {
                       if (timerGuard.isNull()) {
                         return;
                       }
                       auto *dialog = qobject_cast<QMessageBox *>(
                           QApplication::activeModalWidget());
                       if (dialog == nullptr) {
                         return;
                       }
                       for (auto *button : dialog->buttons()) {
                         if (button->text() == buttonText) {
                           ++*promptCount;
                           *informativeText = dialog->informativeText();
                           timerGuard->stop();
                           button->click();
                           return;
                         }
                       }
                     });
    QTimer::singleShot(5000, timer.get(), [timerGuard] {
      if (timerGuard.isNull() || !timerGuard->isActive()) {
        return;
      }
      timerGuard->stop();
      if (auto *const dialog = QApplication::activeModalWidget();
          dialog != nullptr) {
        dialog->close();
      }
    });
    timer->start();
    return timer;
  };

  auto consentTimer = scheduleConsentChoice("Cancel");
  QTest::mouseClick(validate, Qt::LeftButton);
  consentTimer.reset();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Consent was not granted"); },
      std::chrono::milliseconds{5000}));
  QCOMPARE(validationCalls.load(), 0);
  QCOMPARE(*promptCount, 1);
  QVERIFY(informativeText->contains("API version: 1"));
  QVERIFY(informativeText->contains("Source SHA-256:"));

  consentTimer = scheduleConsentChoice("Allow this source");
  QTest::mouseClick(validate, Qt::LeftButton);
  consentTimer.reset();
  const auto validationCompleted = bte::test::waitUntil(
      [status] { return status->text().contains("Strategy is valid"); },
      std::chrono::milliseconds{5000});
  QVERIFY2(validationCompleted,
           qPrintable(QString{"Strategy validation did not complete: "
                              "calls=%1, status='%2', consent prompts=%3"}
                          .arg(validationCalls.load())
                          .arg(status->text())
                          .arg(*promptCount)));
  QCOMPARE(validationCalls.load(), 1);
  QCOMPARE(*promptCount, 2);

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&validationCalls] { return validationCalls.load() == 2; },
      std::chrono::milliseconds{5000}));
  QVERIFY(bte::test::waitUntil([validate] { return validate->isEnabled(); },
                               std::chrono::milliseconds{5000}));
  QCOMPARE(*promptCount, 2);

  editor->setPlainText(source + "# edited source identity\n");
  consentTimer = scheduleConsentChoice("Cancel");
  QTest::mouseClick(validate, Qt::LeftButton);
  consentTimer.reset();
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text().contains("Consent was not granted"); },
      std::chrono::milliseconds{5000}));
  QCOMPARE(validationCalls.load(), 2);
  QCOMPARE(*promptCount, 3);
}

void StrategyTabTest::reportsValidationWorkerFailures() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int invocation = 0;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [&invocation](
          const bte::bindings::PythonStrategyConfiguration &,
          const bte::core::CancellationToken &) -> bte::core::Result<void> {
        switch (invocation.fetch_add(1)) {
        case 0:
          return bte::core::Result<void>{bte::core::makeError(
              bte::core::ErrorCode::invalidArgument, "strategy rejected")};
        case 1:
          throw std::runtime_error{"worker exception"};
        default:
          throw 42;
        }
      },
      [](const std::string &) { return true; }};
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("def create_strategy(params):\n    return None\n");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "Validation failed"; },
      std::chrono::milliseconds{5000}));
  QCOMPARE(diagnostics->toPlainText(), QString{"strategy rejected"});

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "Validation failed"; },
      std::chrono::milliseconds{5000}));
  QCOMPARE(diagnostics->toPlainText(),
           QString{"validation worker failed: worker exception"});

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "Validation failed"; },
      std::chrono::milliseconds{5000}));
  QCOMPARE(diagnostics->toPlainText(), QString{"validation worker failed"});
  QCOMPARE(invocation.load(), 3);
}

void StrategyTabTest::explainsWhenManagedValidationIsUnavailable() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);

  QTest::mouseClick(validate, Qt::LeftButton);

  QCOMPARE(status->text(), QString{"Managed Python validation is unavailable"});
  QVERIFY(validate->isEnabled());
}

void StrategyTabTest::
    usesDefaultManagedValidationRunnerFromApplicationResources() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab;
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);
  editor->setPlainText(
      QString{"# unique validation source %1\n"
              "def create_strategy(params):\n    return None\n"}
          .arg(directory.path()));

  auto [consent, consentTimer] = chooseReplacementButton("Allow this source");
  QTest::mouseClick(validate, Qt::LeftButton);
  consentTimer.reset();

  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "Validation failed"; },
      std::chrono::milliseconds{5000}));
  QVERIFY(*consent);
  const auto validationDiagnostic = diagnostics->toPlainText();
  QVERIFY(validationDiagnostic ==
              "The managed Python runtime profile is not installed." ||
          validationDiagnostic ==
              "Python Strategy is unavailable on this platform.");
}

void StrategyTabTest::cancellationReachesTheValidationWorker() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_bool started = false;
  std::atomic_bool observedCancellation = false;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [&started, &observedCancellation](
          const bte::bindings::PythonStrategyConfiguration &,
          const bte::core::CancellationToken &cancellation) {
        started.store(true);
        while (!cancellation.isCancellationRequested()) {
          std::this_thread::sleep_for(std::chrono::milliseconds{1});
        }
        observedCancellation.store(true);
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::cancelled, "validation canceled")};
      },
      [](const std::string &) { return true; }};
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *cancel =
      tab.findChild<QPushButton *>("pythonStrategyCancelValidationButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(validate != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(status != nullptr);
  QVERIFY(diagnostics != nullptr);

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil([&started] { return started.load(); },
                               std::chrono::milliseconds{5000}));
  QVERIFY(cancel->isEnabled());
  const auto validationStatus = status->text();
  QVERIFY(tab.autosaveDraft());
  QCOMPARE(status->text(), validationStatus);
  QTest::mouseClick(cancel, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [&observedCancellation, validate] {
        return observedCancellation.load() && validate->isEnabled();
      },
      std::chrono::milliseconds{5000}));
  QCOMPARE(status->text(), QString{"Validation canceled"});
  QCOMPARE(diagnostics->toPlainText(), QString{"validation canceled"});
  QVERIFY(!cancel->isEnabled());
}

void StrategyTabTest::cannotSaveDraftWhenItsDestinationIsUnavailable() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto draftDirectory = root / "drafts";
  QVERIFY(std::filesystem::create_directories(draftDirectory));
  const auto blockedDraftPath = draftDirectory / "python-draft.json";
  QVERIFY(std::filesystem::create_directory(blockedDraftPath));
  bte::frontend::StrategyTab tab{draftDirectory, {}};
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("def create_strategy(params):\n    return None\n");
  QVERIFY(!tab.saveDraft());
  QVERIFY(tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel")
              ->text()
              .contains("disk version could not be checked"));
}

void StrategyTabTest::reportsWhenTheDraftPathCannotBeInspected() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  const auto currentDraft = draftDirectory / "python-draft.json";
  bte::frontend::StrategyTab tab{draftDirectory, {}};
  QVERIFY(tab.saveDraft());
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("updated source\n");
  QVERIFY(std::filesystem::remove(currentDraft));
  std::error_code linkError;
  std::filesystem::create_symlink(currentDraft.filename(), currentDraft,
                                  linkError);
  QVERIFY2(!linkError, linkError.message().c_str());

  const auto *draftStatus =
      tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(draftStatus != nullptr);
  QVERIFY(!tab.saveDraft());
  QVERIFY(draftStatus->text().contains("disk version could not be checked"));
}

void StrategyTabTest::autosaveReportsWhenItsDraftDirectoryIsUnavailable() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto blockedDirectory = root / "drafts";
  QVERIFY(writeSourceFile(blockedDirectory, QByteArray{"not a directory"}));
  bte::frontend::StrategyTab tab{blockedDirectory, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(draftStatus != nullptr);

  editor->setPlainText(
      "# changed draft\ndef create_strategy(params):\n    return None\n");

  QVERIFY2(bte::test::waitUntil(
               [draftStatus] {
                 return draftStatus->text().contains(
                     "Cannot create the local Strategy draft folder");
               },
               std::chrono::milliseconds{2000}),
           qPrintable(draftStatus->text()));
  QVERIFY(std::filesystem::is_regular_file(blockedDirectory));
}

void StrategyTabTest::
    preservesCurrentDraftWhenItsRecoveryCopyCannotBeWritten() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto draftDirectory = root / "drafts";
  bte::frontend::StrategyTab tab{draftDirectory, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(draftStatus != nullptr);
  editor->setPlainText("first valid generation\n");
  QVERIFY(tab.saveDraft());
  const auto currentPath = draftDirectory / "python-draft.json";
  QFile currentBefore{QString::fromStdString(currentPath.string())};
  QVERIFY(currentBefore.open(QIODevice::ReadOnly));
  const auto currentBytes = currentBefore.readAll();
  QVERIFY(std::filesystem::create_directory(draftDirectory /
                                            "python-draft.previous.json"));

  editor->setPlainText("second generation\n");

  QVERIFY(!tab.saveDraft());
  QVERIFY(
      draftStatus->text().contains("Cannot preserve the previous valid draft"));
  QFile currentAfter{QString::fromStdString(currentPath.string())};
  QVERIFY(currentAfter.open(QIODevice::ReadOnly));
  QCOMPARE(currentAfter.readAll(), currentBytes);
}

void StrategyTabTest::ignoresValidationForAnEditedDraft() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::promise<void> entered;
  std::promise<void> release;
  auto releaseFuture = release.get_future().share();
  auto runner = [&entered, releaseFuture](
                    const bte::bindings::PythonStrategyConfiguration &,
                    const bte::core::CancellationToken &) {
    entered.set_value();
    releaseFuture.wait();
    return bte::core::Result<void>{};
  };
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, runner,
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QTest::mouseClick(
      tab.findChild<QPushButton *>("pythonStrategyValidateButton"),
      Qt::LeftButton);
  entered.get_future().wait();
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  const auto pendingOperationStatus = status->text();
  editor->appendPlainText("# changed while worker was running");
  const auto editingPreservedPendingStatus =
      status->text() == pendingOperationStatus;
  release.set_value();
  QVERIFY(editingPreservedPendingStatus);
  QVERIFY(bte::test::waitUntil(
      [&tab] {
        return tab.findChild<QLabel *>("pythonStrategyStatusLabel")
            ->text()
            .contains("earlier result was ignored");
      },
      std::chrono::milliseconds{5000}));
}

void StrategyTabTest::useInBacktestEmitsTheCurrentSourceAndParameters() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  editor->setPlainText("def create_strategy(params):\n    return None\n");
  QSignalSpy spy{&tab, &bte::frontend::StrategyTab::useInBacktest};
  QTest::mouseClick(
      tab.findChild<QPushButton *>("pythonStrategyUseInBacktestButton"),
      Qt::LeftButton);
  QCOMPARE(spy.size(), 1);
  QCOMPARE(spy.at(0).at(0).toString(), editor->toPlainText());
  QCOMPARE(spy.at(0).at(1).toString(), tab.canonicalParametersJson());
}

void StrategyTabTest::runRequestsExecutionOfCurrentSource() {
  QTemporaryDir directory;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  editor->setPlainText("def create_strategy(params):\n    return None\n");
  auto *run = tab.findChild<QPushButton *>("pythonStrategyRunButton");
  QVERIFY(run != nullptr);
  QSignalSpy spy{&tab, &bte::frontend::StrategyTab::runRequested};
  QTest::mouseClick(run, Qt::LeftButton);
  QCOMPARE(spy.size(), 1);
  QCOMPARE(spy.at(0).at(0).toString(), editor->toPlainText());
  QCOMPARE(spy.at(0).at(1).toString(), tab.canonicalParametersJson());
}

void StrategyTabTest::ignoresRunOutputAfterDraftChanges() {
  QTemporaryDir directory;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *run = tab.findChild<QPushButton *>("pythonStrategyRunButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  editor->setPlainText("first source");
  QTest::mouseClick(run, Qt::LeftButton);
  editor->setPlainText("second source");
  const auto currentStatus = status->text();
  tab.showRunUpdate("Completed", false, "old output");
  QCOMPARE(status->text(), currentStatus);
  QVERIFY(!diagnostics->toPlainText().contains("old output"));
}

void StrategyTabTest::cancelRequestsActiveStrategyRunCancellation() {
  QTemporaryDir directory;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto *cancel =
      tab.findChild<QPushButton *>("pythonStrategyCancelValidationButton");
  auto *run = tab.findChild<QPushButton *>("pythonStrategyRunButton");
  auto *check = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  QSignalSpy canceled{&tab, &bte::frontend::StrategyTab::cancelRunRequested};
  tab.showRunUpdate("Running", true, {});
  QVERIFY(cancel->isEnabled());
  QVERIFY(!run->isEnabled());
  QVERIFY(!check->isEnabled());
  QTest::mouseClick(cancel, Qt::LeftButton);
  QCOMPARE(canceled.size(), 1);
  tab.showRunUpdate("Canceled", false, "worker output");
  const auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  QVERIFY(diagnostics != nullptr);
  QCOMPARE(diagnostics->toPlainText(), QString{"worker output"});
  QVERIFY(run->isEnabled());
  QVERIFY(check->isEnabled());
}

void StrategyTabTest::apiGuideIsAvailableFromEditor() {
  QTemporaryDir directory;
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  QVERIFY(tab.findChild<QWidget *>("pythonStrategyActionsSeparator") ==
          nullptr);
  auto *help = tab.findChild<QPushButton *>("pythonStrategyApiGuideButton");
  QVERIFY(help != nullptr);
  bool guideVisible = false;
  QTimer::singleShot(0, [&guideVisible] {
    auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
    if (dialog != nullptr) {
      auto *text =
          dialog->findChild<QTextBrowser *>("pythonStrategyApiGuideText");
      guideVisible =
          text != nullptr &&
          text->toPlainText().contains("create_strategy(params)") &&
          text->toPlainText().contains("ctx.history(ctx.symbol, count=5)");
      dialog->accept();
    }
  });
  QTest::mouseClick(help, Qt::LeftButton);
  QVERIFY(guideVisible);
}

void StrategyTabTest::exportsNormalizedUtf8SourceAtomically() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  const QString source{u"# strategy \U0001F9EA\r\n"
                       u"def create_strategy(params):\r\n    return None\r"};
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText(source);
  const auto destination =
      std::filesystem::path{directory.path().toStdString()} / "strategy.py";
  QVERIFY(tab.exportSourceFile(destination));
  QFile exported{QString::fromStdString(destination.string())};
  QVERIFY(exported.open(QIODevice::ReadOnly));
  const QByteArray normalizedSource{
      "# strategy \xf0\x9f\xa7\xaa\n"
      "def create_strategy(params):\n    return None\n"};
  QCOMPARE(exported.readAll(), normalizedSource);
  QVERIFY(!tab.exportSourceFile(destination.parent_path() / "strategy.txt"));
  QCOMPARE(tab.sourceUtf8(), normalizedSource.toStdString());
}

void StrategyTabTest::reportsWhenThePythonExportDestinationCannotBeWritten() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto root = std::filesystem::path{directory.path().toStdString()};
  const auto blockedParent = root / "file-parent";
  QVERIFY(writeSourceFile(blockedParent, QByteArray{"not a directory"}));
  bte::frontend::StrategyTab tab{root / "drafts", {}};
  tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
      ->setPlainText("def create_strategy(params):\n    return None\n");

  QVERIFY(!tab.exportSourceFile(blockedParent / "strategy.py"));

  QVERIFY(tab.findChild<QLabel *>("pythonStrategyStatusLabel")
              ->text()
              .contains("Cannot write Python source file"));

  const auto occupiedTarget = root / "occupied.py";
  QVERIFY(std::filesystem::create_directories(occupiedTarget));
  const auto preservedFile = occupiedTarget / "existing.txt";
  QVERIFY(writeSourceFile(preservedFile, QByteArray{"keep existing data"}));
  QVERIFY(!tab.exportSourceFile(occupiedTarget));
  const auto status =
      tab.findChild<QLabel *>("pythonStrategyStatusLabel")->text();
  QVERIFY(status.contains("Cannot write Python source file") ||
          status.contains("Cannot atomically export Python source file"));
  QFile preserved{QString::fromStdString(preservedFile.string())};
  QVERIFY(preserved.open(QIODevice::ReadOnly));
  QCOMPARE(preserved.readAll(), QByteArray{"keep existing data"});
}

void StrategyTabTest::rejectsUnpairedSurrogatesBeforeValidationOrExport() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  std::atomic_int validationCalls = 0;
  const auto root = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{
      root,
      [&validationCalls](const bte::bindings::PythonStrategyConfiguration &,
                         const bte::core::CancellationToken &) {
        ++validationCalls;
        return bte::core::Result<void>{};
      },
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);

  editor->setPlainText(QString{QChar{0xd800}});
  QCOMPARE(editor->toPlainText().size(), 1);
  QCOMPARE(editor->toPlainText().front().unicode(), ushort{0xd800});
  QTest::mouseClick(validate, Qt::LeftButton);
  QCOMPARE(validationCalls.load(), 0);
  QVERIFY(status->text().contains("Source is invalid"));

  editor->setPlainText(QString{QChar{0xdc00}});
  QCOMPARE(editor->toPlainText().size(), 1);
  QCOMPARE(editor->toPlainText().front().unicode(), ushort{0xdc00});
  const auto exportPath = root / "invalid-surrogate.py";
  QVERIFY(!tab.exportSourceFile(exportPath));
  QVERIFY(status->text().contains("Source must be valid UTF-8"));
  QVERIFY(!std::filesystem::exists(exportPath));
}

void StrategyTabTest::strategyWorkspaceReflowsAtResponsiveThreshold() {
  bte::frontend::StrategyTab tab;
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  tab.show();

  tab.resize(959, 768);
  QApplication::processEvents();
  QVERIFY(tab.findChild<QWidget *>("pythonStrategyParameters") == nullptr);
  QVERIFY(editor->isVisible());
  tab.resize(960, 768);
  QApplication::processEvents();
  QVERIFY(tab.findChild<QWidget *>("pythonStrategyParameters") == nullptr);
  QVERIFY(editor->isVisible());
}

void StrategyTabTest::
    diagnosticsDisclosureIsHiddenWhenEmptyAndKeyboardOperableWhenPresent() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()},
      [](const bte::bindings::PythonStrategyConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<void>{
            bte::core::makeError(bte::core::ErrorCode::invalidArgument,
                                 "Validation detail remains selectable.")};
      },
      [](const std::string &) { return true; }};
  auto *disclosure =
      tab.findChild<QToolButton *>("pythonStrategyDiagnosticsDisclosure");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  QVERIFY(disclosure != nullptr);
  QVERIFY(diagnostics != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(status != nullptr);
  tab.show();
  QApplication::processEvents();
  QVERIFY(!disclosure->isVisible());
  QVERIFY(!diagnostics->isVisible());

  disclosure->setChecked(true);
  QVERIFY(!disclosure->isChecked());
  QVERIFY(!diagnostics->isVisible());

  QTest::mouseClick(validate, Qt::LeftButton);
  QVERIFY(bte::test::waitUntil(
      [status] { return status->text() == "Validation failed"; },
      std::chrono::milliseconds{5000}));
  QVERIFY(disclosure->isVisible());
  QVERIFY(!diagnostics->isVisible());
  QVERIFY(disclosure->accessibleName().contains("diagnostics"));

  disclosure->setFocus();
  QTest::keyClick(disclosure, Qt::Key_Space);
  QVERIFY(disclosure->isChecked());
  QVERIFY(diagnostics->isVisible());
  QVERIFY(diagnostics->isReadOnly());
  QVERIFY(diagnostics->textInteractionFlags().testFlag(
      Qt::TextSelectableByKeyboard));

  diagnostics->setFocus();
  QTest::keyClick(diagnostics, Qt::Key_A, Qt::ControlModifier);
  QVERIFY(diagnostics->textCursor().hasSelection());
  QTest::keyClick(diagnostics, Qt::Key_C, Qt::ControlModifier);
  QCOMPARE(QApplication::clipboard()->text(),
           QString{"Validation detail remains selectable."});

  diagnostics->clear();
  disclosure->setChecked(false);
  QVERIFY(!disclosure->isVisible());
  QVERIFY(!diagnostics->isVisible());
}

void StrategyTabTest::strategyActionsRemainReachableAtSupportedSizes() {
  bte::frontend::StrategyTab tab;
  auto *load = tab.findChild<QPushButton *>("pythonStrategyLoadButton");
  auto *exportSource =
      tab.findChild<QPushButton *>("pythonStrategyExportButton");
  auto *save = tab.findChild<QPushButton *>("pythonStrategySaveDraftButton");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *cancel =
      tab.findChild<QPushButton *>("pythonStrategyCancelValidationButton");
  auto *use = tab.findChild<QPushButton *>("pythonStrategyUseInBacktestButton");
  QVERIFY(load != nullptr);
  QVERIFY(exportSource != nullptr);
  QVERIFY(save != nullptr);
  QVERIFY(validate != nullptr);
  QVERIFY(cancel != nullptr);
  QVERIFY(use != nullptr);
  QCOMPARE(use->property("visualRole").toString(), QString{"primary"});

  const std::array sizes{QSize{1024, 768}, QSize{1200, 800}, QSize{1440, 900}};
  const std::array actions{load, exportSource, save, validate, cancel, use};
  for (const auto &size : sizes) {
    tab.resize(size);
    tab.show();
    QApplication::processEvents();
    for (auto *action : actions) {
      QVERIFY2(action->isVisible(), "A Strategy action is not visible");
      QVERIFY(!action->accessibleName().isEmpty());
      const auto actionBounds =
          QRect{action->mapTo(&tab, QPoint{0, 0}), action->size()};
      QVERIFY2(tab.rect().contains(actionBounds),
               "A Strategy action is clipped by the page bounds");
    }
    QVERIFY(load->isEnabled());
    QVERIFY(exportSource->isEnabled());
    QVERIFY(save->isEnabled());
    QVERIFY(validate->isEnabled());
    QVERIFY(!cancel->isEnabled());
    QVERIFY(use->isEnabled());
  }

  QWidget *focus = load;
  const std::array<QWidget *, 5> focusOrder{exportSource, save, validate,
                                            cancel, use};
  for (auto *expected : focusOrder) {
    focus = focus->nextInFocusChain();
    while (focus != expected && focus != load) {
      focus = focus->nextInFocusChain();
    }
    QCOMPARE(focus, expected);
  }
}

void StrategyTabTest::
    builtInSampleHandlesIncompleteHistoryAndEmitsValidOrder() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  bte::frontend::StrategyTab tab{
      std::filesystem::path{directory.path().toStdString()}, {}};
  auto created = bte::bindings::python::PythonWorkerStrategy::createForTesting(
      BTE_TEST_PYTHON_EXECUTABLE, BTE_PYTHON_WORKER_BOOTSTRAP_PATH,
      tab.sourceUtf8(),
      nlohmann::json{{"fast_period", 2}, {"slow_period", 3}, {"quantity", 1}},
      true);
#if defined(_WIN32)
  QVERIFY(!created.ok());
  QCOMPARE(created.error().code, bte::core::ErrorCode::runtimeUnavailable);
#else
  QVERIFY2(created.ok(), created.ok() ? "" : created.error().message.c_str());
  auto strategy = std::move(created).value();

  auto positionShares = std::int64_t{};
  const auto market = [&strategy, &positionShares](
                          const double fast, const std::optional<double> slow,
                          const std::int64_t timestamp) {
    const auto indicator = [](const double value) {
      return bte::indicators::IndicatorValue{
          .value = value, .domain = bte::indicators::NumericDomain::scalar};
    };
    const std::array<bte::strategy::StrategyIndicatorValue, 2> indicators{{
        {.name = "fast", .value = indicator(fast)},
        {.name = "slow",
         .value =
             slow.has_value() ? std::optional{indicator(*slow)} : std::nullopt},
    }};
    const bte::strategy::StrategyContext context{
        .symbol = "AAPL",
        .bar =
            bte::core::Bar{.ts = bte::core::Timestamp{std::chrono::milliseconds{
                               timestamp}},
                           .open = 10.0,
                           .high = 11.0,
                           .low = 9.0,
                           .close = 10.5,
                           .volume = 100.0},
        .cashMicrodollars = 100'000'000,
        .equityMicrodollars = 100'000'000,
        .positionShares = positionShares,
        .markPriceNanodollars = 10'500'000'000,
        .indicatorValues = indicators};
    return strategy->onMarket(context);
  };

  const auto incomplete = market(1.0, std::nullopt, 1'700'000'000'000LL);
  QVERIFY2(incomplete.ok(),
           incomplete.ok() ? "" : incomplete.error().message.c_str());
  QVERIFY(incomplete.value().empty());

  const auto firstComplete = market(1.0, 2.0, 1'700'000'003'600'000LL);
  QVERIFY2(firstComplete.ok(),
           firstComplete.ok() ? "" : firstComplete.error().message.c_str());
  QVERIFY(firstComplete.value().empty());

  const auto crossover = market(3.0, 2.0, 1'700'000'007'200'000LL);
  QVERIFY2(crossover.ok(),
           crossover.ok() ? "" : crossover.error().message.c_str());
  QCOMPARE(crossover.value().size(), 1U);
  QCOMPARE(crossover.value().front().kind,
           bte::strategy::StrategyCommandKind::buyMarket);
  QCOMPARE(crossover.value().front().quantityShares, 1);
  positionShares = 1;

  const auto downCross = market(1.0, 2.0, 1'700'000'010'800'000LL);
  QVERIFY2(downCross.ok(),
           downCross.ok() ? "" : downCross.error().message.c_str());
  QCOMPARE(downCross.value().size(), 1U);
  QCOMPARE(downCross.value().front().kind,
           bte::strategy::StrategyCommandKind::closePosition);
  strategy->onCancel();
  const auto diagnostics = strategy->takeDiagnostics();
  QCOMPARE(diagnostics.records.size(), 1U);
  QCOMPARE(diagnostics.records.front().message, std::string{"stdout"});
  const auto fields =
      nlohmann::json::parse(diagnostics.records.front().canonicalFieldsJson);
  const auto output = QByteArray::fromBase64(
      QByteArray::fromStdString(fields.at("base64").get<std::string>()));
  QVERIFY(output.contains("[WARMUP]"));
  QVERIFY(output.contains("[READY]"));
  QVERIFY(output.contains("[BUY SIGNAL]"));
  QVERIFY(output.contains("[EXIT SIGNAL]"));
#endif
}

void StrategyTabTest::preservesUnrecoverableDraftsWhenTheTabCloses() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto path = std::filesystem::path{directory.path().toStdString()};
  const auto currentPath = path / "python-draft.json";
  const auto previousPath = path / "python-draft.previous.json";
  const QByteArray currentBytes{"{invalid-current"};
  const QByteArray previousBytes{"{invalid-previous"};
  for (const auto &[filePath, bytes] :
       {std::pair{currentPath, currentBytes},
        std::pair{previousPath, previousBytes}}) {
    QFile file{QString::fromStdString(filePath.string())};
    QVERIFY(file.open(QIODevice::WriteOnly));
    QCOMPARE(file.write(bytes), static_cast<qint64>(bytes.size()));
  }

  {
    bte::frontend::StrategyTab tab{path, {}};
    const auto *editor =
        tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    QVERIFY(editor != nullptr);
    QVERIFY(editor->toPlainText().isEmpty());
  }

  for (const auto &[filePath, expected] :
       {std::pair{currentPath, currentBytes},
        std::pair{previousPath, previousBytes}}) {
    QFile file{QString::fromStdString(filePath.string())};
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), expected);
  }

  {
    bte::frontend::StrategyTab tab{path, {}};
    tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor")
        ->setPlainText("def create_strategy(params):\n    return None\n");
    QVERIFY(!tab.autosaveDraft());
    QFile current{QString::fromStdString(currentPath.string())};
    QVERIFY(current.open(QIODevice::ReadOnly));
    QCOMPARE(current.readAll(), currentBytes);
    current.close();
    QVERIFY(tab.saveDraft());
  }
  QFile replaced{QString::fromStdString(currentPath.string())};
  QVERIFY(replaced.open(QIODevice::ReadOnly));
  QVERIFY(replaced.readAll() != currentBytes);
}

void StrategyTabTest::unchangedAutosavesPreservePreviousDistinctDraft() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  editor->setPlainText("# generation A\n");
  QVERIFY(tab.saveDraft());
  editor->setPlainText("# generation B\n");
  QVERIFY(tab.saveDraft());
  QVERIFY(tab.autosaveDraft());
  QVERIFY(tab.autosaveDraft());
  QFile previous{
      QString::fromStdString((drafts / "python-draft.previous.json").string())};
  QVERIFY(previous.open(QIODevice::ReadOnly));
  const auto saved = previous.readAll();
  QVERIFY(saved.contains("generation A"));
  QVERIFY(!saved.contains("generation B"));
  previous.close();
  editor->setPlainText("# generation C\n");
  QVERIFY(tab.autosaveDraft());
  QVERIFY(previous.open(QIODevice::ReadOnly));
  QVERIFY(previous.readAll().contains("generation B"));
}

void StrategyTabTest::
    staleInstanceCannotOverwriteNewerDraftAndKeepsLocalEdits() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts = std::filesystem::path{directory.path().toStdString()};
  {
    bte::frontend::StrategyTab seed{drafts, {}};
    auto *editor =
        seed.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
    QVERIFY(editor != nullptr);
    editor->setPlainText("# original generation\n");
    QVERIFY(seed.saveDraft());
  }

  bte::frontend::StrategyTab first{drafts, {}};
  bte::frontend::StrategyTab stale{drafts, {}};
  auto *firstEditor =
      first.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *staleEditor =
      stale.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *staleDraftStatus =
      stale.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  auto *staleSave =
      stale.findChild<QPushButton *>("pythonStrategySaveDraftButton");
  QVERIFY(firstEditor != nullptr);
  QVERIFY(staleEditor != nullptr);
  QVERIFY(staleDraftStatus != nullptr);
  QVERIFY(staleSave != nullptr);

  firstEditor->setPlainText("# newer generation\n");
  QVERIFY(first.saveDraft());
  staleEditor->setPlainText("# stale local edits\n");

  QTest::mouseClick(staleSave, Qt::LeftButton);
  QCOMPARE(staleEditor->toPlainText(), QString{"# stale local edits\n"});
  QVERIFY(staleDraftStatus->text().contains("changed in another window"));
  QFile current{
      QString::fromStdString((drafts / "python-draft.json").string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto currentBytes = current.readAll();
  QVERIFY(currentBytes.contains("newer generation"));
  QVERIFY(!currentBytes.contains("stale local edits"));
  QFile previous{
      QString::fromStdString((drafts / "python-draft.previous.json").string())};
  QVERIFY(previous.open(QIODevice::ReadOnly));
  const auto previousBytes = previous.readAll();
  QVERIFY(previousBytes.contains("original generation"));
  QVERIFY(!previousBytes.contains("newer generation"));
}

void StrategyTabTest::concurrentWriterLockPreventsDraftRotation() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts = std::filesystem::path{directory.path().toStdString()};
  bte::frontend::StrategyTab tab{drafts, {}};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(draftStatus != nullptr);
  editor->setPlainText("# saved generation\n");
  QVERIFY(tab.saveDraft());

  QFile current{
      QString::fromStdString((drafts / "python-draft.json").string())};
  {
    QLockFile otherWindowLock{
        QString::fromStdString((drafts / "python-draft.lock").string())};
    QVERIFY(otherWindowLock.tryLock(0));
    editor->setPlainText("# pending generation\n");
    QVERIFY(bte::test::waitUntil(
        [draftStatus] {
          return draftStatus->text().contains("another window is saving");
        },
        std::chrono::milliseconds{2000}));
    QVERIFY(draftStatus->text().contains("another window is saving"));
    QVERIFY(current.open(QIODevice::ReadOnly));
    QVERIFY(current.readAll().contains("saved generation"));
    current.close();
  }

  QVERIFY(bte::test::waitUntil(
      [&current] {
        if (!current.open(QIODevice::ReadOnly)) {
          return false;
        }
        const auto bytes = current.readAll();
        current.close();
        return bytes.contains("pending generation");
      },
      std::chrono::milliseconds{2000}));
}

void StrategyTabTest::shutdownWaitsForConcurrentWriterBeforeAutosave() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts = std::filesystem::path{directory.path().toStdString()};
  auto tab = std::make_unique<bte::frontend::StrategyTab>(
      drafts, bte::frontend::StrategyTab::ValidationRunner{});
  auto *editor = tab->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  QVERIFY(editor != nullptr);
  QVERIFY(tab->saveDraft());
  editor->setPlainText("# pending shutdown generation\n");

  std::atomic_bool releaseWriter{false};
  std::atomic_bool writerLocked{false};
  auto lockHolder = std::async(std::launch::async, [&] {
    QLockFile otherWindowLock{
        QString::fromStdString((drafts / "python-draft.lock").string())};
    if (!otherWindowLock.tryLock(0)) {
      return;
    }
    writerLocked.store(true);
    while (!releaseWriter.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
  });
  if (!bte::test::waitUntil([&writerLocked] { return writerLocked.load(); },
                            std::chrono::milliseconds{1000})) {
    releaseWriter.store(true);
    lockHolder.wait();
    QVERIFY(writerLocked.load());
    return;
  }

  auto delayedRelease = std::async(std::launch::async, [&releaseWriter] {
    std::this_thread::sleep_for(std::chrono::milliseconds{150});
    releaseWriter.store(true);
  });
  tab.reset();
  delayedRelease.get();
  lockHolder.get();

  QFile current{
      QString::fromStdString((drafts / "python-draft.json").string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  QVERIFY(current.readAll().contains("pending shutdown generation"));
}

void StrategyTabTest::shutdownLockTimeoutPreservesExistingDraft() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto drafts = std::filesystem::path{directory.path().toStdString()};
  auto tab = std::make_unique<bte::frontend::StrategyTab>(
      drafts, bte::frontend::StrategyTab::ValidationRunner{});
  auto *editor = tab->findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *draftStatus =
      tab->findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  QVERIFY(editor != nullptr);
  QVERIFY(draftStatus != nullptr);
  QVERIFY(tab->saveDraft());

  const auto currentPath = drafts / "python-draft.json";
  QFile current{QString::fromStdString(currentPath.string())};
  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto originalBytes = current.readAll();
  current.close();
  editor->setPlainText("# pending shutdown generation\n");

  std::atomic_bool releaseWriter{false};
  std::atomic_bool writerLocked{false};
  auto lockHolder = std::async(std::launch::async, [&] {
    QLockFile otherWindowLock{
        QString::fromStdString((drafts / "python-draft.lock").string())};
    if (!otherWindowLock.tryLock(0)) {
      return;
    }
    writerLocked.store(true);
    while (!releaseWriter.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
    }
  });
  AsyncWriterCleanup lockCleanup{releaseWriter, lockHolder};
  if (!bte::test::waitUntil([&writerLocked] { return writerLocked.load(); },
                            std::chrono::milliseconds{1000})) {
    QVERIFY(writerLocked.load());
    return;
  }

  const auto started = std::chrono::steady_clock::now();
  const auto prepared = tab->prepareForShutdown();
  const auto elapsed = std::chrono::steady_clock::now() - started;
  QVERIFY(!prepared);
  QVERIFY(draftStatus->text().contains("another window is saving"));
  QVERIFY(elapsed >= std::chrono::milliseconds{1900});
  QVERIFY(elapsed < std::chrono::seconds{3});
  QVERIFY(current.open(QIODevice::ReadOnly));
  QCOMPARE(current.readAll(), originalBytes);
  current.close();

  releaseWriter.store(true);
  lockHolder.wait();
  QVERIFY(tab->prepareForShutdown());
  tab.reset();

  QVERIFY(current.open(QIODevice::ReadOnly));
  const auto savedBytes = current.readAll();
  QVERIFY(savedBytes.contains("pending shutdown generation"));
  QFile previous{
      QString::fromStdString((drafts / "python-draft.previous.json").string())};
  QVERIFY(previous.open(QIODevice::ReadOnly));
  QCOMPARE(previous.readAll(), originalBytes);
}

void StrategyTabTest::autosaveFailureDoesNotOverwriteValidationFailure() {
  QTemporaryDir directory;
  QVERIFY(directory.isValid());
  const auto draftDirectory =
      std::filesystem::path{directory.path().toStdString()};
  std::filesystem::create_directories(draftDirectory);
  bte::frontend::StrategyTab tab{
      draftDirectory,
      [](const bte::bindings::PythonStrategyConfiguration &,
         const bte::core::CancellationToken &) {
        return bte::core::Result<void>{bte::core::makeError(
            bte::core::ErrorCode::internal, "validation diagnostic")};
      },
      [](const std::string &) { return true; }};
  auto *editor = tab.findChild<QPlainTextEdit *>("pythonStrategySourceEditor");
  auto *status = tab.findChild<QLabel *>("pythonStrategyStatusLabel");
  auto *draftStatus = tab.findChild<QLabel *>("pythonStrategyDraftStatusLabel");
  auto *diagnostics =
      tab.findChild<QPlainTextEdit *>("pythonStrategyDiagnostics");
  auto *validate = tab.findChild<QPushButton *>("pythonStrategyValidateButton");
  auto *draftTimer = tab.findChild<QTimer *>();
  QVERIFY(editor && status && draftStatus && diagnostics && validate &&
          draftTimer);

  QLockFile otherWindowLock{
      QString::fromStdString((draftDirectory / "python-draft.lock").string())};
  QVERIFY(otherWindowLock.tryLock(0));
  draftTimer->setInterval(60000);
  editor->setPlainText("def create_strategy(params):\n    return None\n");
  validate->click();
  QVERIFY(bte::test::waitUntil(
      [&] { return status->text() == "Validation failed"; }));
  draftTimer->stop();
  draftTimer->setInterval(1);
  draftTimer->start();
  QVERIFY(bte::test::waitUntil(
      [&] { return draftStatus->text().contains("another window is saving"); },
      std::chrono::milliseconds{2000}));

  QCOMPARE(status->text(), QString{"Validation failed"});
  QCOMPARE(diagnostics->toPlainText(), QString{"validation diagnostic"});
}

} // namespace

QTEST_MAIN(StrategyTabTest)

#include "UnitTest_StrategyTab.moc"

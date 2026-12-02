#include "PythonSourceEditor.h"

#include <QApplication>
#include <QColor>
#include <QFont>
#include <QImage>
#include <QRect>
#include <QScrollBar>
#include <QTest>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextLayout>
#include <QWidget>

#include <optional>
#include <utility>

namespace {

std::optional<QTextCharFormat> formatAt(const QTextBlock &block,
                                        const int position) {
  for (const auto &range : block.layout()->formats()) {
    if (position >= range.start && position < range.start + range.length) {
      return range.format;
    }
  }
  return std::nullopt;
}

class PythonSourceEditorTest final : public QObject {
  Q_OBJECT

private slots:
  void lineNumberGutterTracksDocument();
  void pythonTokensReceiveReadableFormattingWithoutChangingSource();
};

void PythonSourceEditorTest::lineNumberGutterTracksDocument() {
  bte::frontend::internal::PythonSourceEditor editor;
  editor.resize(640, 400);
  editor.show();
  QApplication::processEvents();

  auto *gutter = editor.findChild<QWidget *>("pythonSourceLineNumberArea");
  QVERIFY(gutter != nullptr);
  QVERIFY(gutter->sizeHint().width() > 0);
  QCOMPARE(editor.document()->blockCount(), 1);
  const auto oneDigitWidth = gutter->width();
  QVERIFY(oneDigitWidth > 0);
  QVERIFY(oneDigitWidth >= 24);

  editor.setPlainText("1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");
  QApplication::processEvents();
  QCOMPARE(editor.document()->blockCount(), 13);
  QVERIFY(gutter->width() > oneDigitWidth);

  auto hiddenBlock = editor.document()->findBlockByNumber(2);
  QVERIFY(hiddenBlock.isValid());
  hiddenBlock.setVisible(false);
  hiddenBlock.setLineCount(0);
  editor.document()->markContentsDirty(hiddenBlock.position(),
                                       hiddenBlock.length());
  QApplication::processEvents();
  QVERIFY(!hiddenBlock.isVisible());
  QImage hiddenGutterImage{gutter->size(), QImage::Format_ARGB32_Premultiplied};
  gutter->render(&hiddenGutterImage);

  editor.resize(640, 80);
  QApplication::processEvents();
  QVERIFY(editor.verticalScrollBar()->maximum() > 0);
  editor.verticalScrollBar()->setValue(editor.verticalScrollBar()->maximum());
  QApplication::processEvents();
  QImage scrolledGutterImage{gutter->size(),
                             QImage::Format_ARGB32_Premultiplied};
  const auto partialPaintRegion =
      QRect{0, gutter->height() - 1, gutter->width(), 1};
  gutter->repaint(partialPaintRegion);
  gutter->render(&scrolledGutterImage);

  editor.setPlainText("single line\n");
  QApplication::processEvents();
  QCOMPARE(editor.document()->blockCount(), 2);
  QVERIFY(gutter->width() < oneDigitWidth + 4);

  QImage gutterImage{gutter->size(), QImage::Format_ARGB32_Premultiplied};
  gutterImage.fill(editor.palette().alternateBase().color());
  gutter->render(&gutterImage);
  bool hasLineNumberInk = false;
  for (int y = 0; y < gutterImage.height() && !hasLineNumberInk; ++y) {
    for (int x = 0; x < gutterImage.width(); ++x) {
      if (gutterImage.pixelColor(x, y) !=
          editor.palette().alternateBase().color()) {
        hasLineNumberInk = true;
        break;
      }
    }
  }
  QVERIFY(hasLineNumberInk);
}

void PythonSourceEditorTest::
    pythonTokensReceiveReadableFormattingWithoutChangingSource() {
  bte::frontend::internal::PythonSourceEditor editor;
  const auto source = QString{"def create_strategy(params):\n"
                              "    # Keep the configured value.\n"
                              "    label = \"shares\"\n"
                              "    return 42\n"};
  editor.setPlainText(source);
  QApplication::processEvents();

  QCOMPARE(editor.toPlainText(), source);
  QVERIFY(!editor.isReadOnly());
  const auto keyword = formatAt(editor.document()->findBlockByNumber(0), 0);
  const auto comment = formatAt(editor.document()->findBlockByNumber(1), 4);
  const auto string = formatAt(editor.document()->findBlockByNumber(2), 12);
  const auto number = formatAt(editor.document()->findBlockByNumber(3), 11);
  QVERIFY(keyword.has_value());
  QVERIFY(comment.has_value());
  QVERIFY(string.has_value());
  QVERIFY(number.has_value());
  QCOMPARE(keyword->fontWeight(), QFont::Bold);
  QVERIFY(keyword->foreground().color() != editor.palette().text().color());
  QVERIFY(comment->foreground().color() != editor.palette().text().color());
  QVERIFY(string->foreground().color() != editor.palette().text().color());
  QVERIFY(number->foreground().color() != editor.palette().text().color());

  const auto largeSource = QString(1024 * 1024, QChar{u'x'});
  editor.setPlainText(largeSource);
  QCOMPARE(editor.toPlainText(), largeSource);
  editor.moveCursor(QTextCursor::End);
  QTest::keyClicks(&editor, "y");
  QVERIFY(!editor.isReadOnly());
  QCOMPARE(editor.toPlainText().size(), largeSource.size() + 1);
}

} // namespace

QTEST_MAIN(PythonSourceEditorTest)
#include "UnitTest_PythonSourceEditor.moc"

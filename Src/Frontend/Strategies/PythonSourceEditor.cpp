#include "PythonSourceEditor.h"
#include <QList>
#include <QtGui/qkeysequence.h>
#include <QtGui/qtextcursor.h>
#include <QtWidgets/qlineedit.h>

#include <QBrush>
#include <QColor>
#include <QFont>
#include <QInputDialog>
#include <QObject>
#include <QPainter>
#include <QRegularExpression>
#include <QShortcut>
#include <QString>
#include <QSyntaxHighlighter>
#include <QWidget>
#include <QtCore/Qt>
#include <QtCore/qchar.h>
#include <QtCore/qflags.h>
#include <QtCore/qnumeric.h>
#include <QtCore/qsize.h>
#include <QtGui/qfontmetrics.h>
#include <QtGui/qpalette.h>
#include <QtGui/qtextdocument.h>
#include <QtGui/qtextformat.h>
#include <QtGui/qtextobject.h>

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

namespace bte::frontend::internal {

class PythonSourceEditor::LineNumberArea final : public QWidget {
public:
  explicit LineNumberArea(PythonSourceEditor *editor)
      : QWidget(editor), editor_{editor} {
    setObjectName("pythonSourceLineNumberArea");
    setAccessibleName(tr("Python source line numbers"));
    setFocusPolicy(Qt::NoFocus);
  }

  [[nodiscard]] QSize sizeHint() const override {
    return QSize{editor_->lineNumberAreaWidth(), 0};
  }

protected:
  void paintEvent(QPaintEvent *event) override {
    editor_->lineNumberAreaPaintEvent(event);
  }

private:
  PythonSourceEditor *editor_;
};

class PythonSourceEditor::SyntaxHighlighter final : public QSyntaxHighlighter {
public:
  SyntaxHighlighter(QTextDocument *document, const QPalette &palette)
      : QSyntaxHighlighter(document) {
    const auto dark = palette.color(QPalette::Base).lightness() < 128;
    const auto color = [dark](const char *light, const char *darkMode) {
      return QColor{dark ? darkMode : light};
    };

    QTextCharFormat keyword;
    keyword.setForeground(QBrush{color("#7B2CBF", "#C792EA")});
    keyword.setFontWeight(QFont::Bold);
    rules_.push_back(
        {QRegularExpression{
             R"(\b(?:and|as|assert|async|await|break|class|continue|def|del|elif|else|except|finally|for|from|global|if|import|in|is|lambda|nonlocal|not|or|pass|raise|return|try|while|with|yield|False|None|True)\b)"},
         std::move(keyword)});

    QTextCharFormat string;
    string.setForeground(QBrush{color("#A34D1A", "#E6A15C")});
    rules_.push_back(
        {QRegularExpression{R"re((?:"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'))re"},
         std::move(string)});

    QTextCharFormat number;
    number.setForeground(QBrush{color("#2563A6", "#80B6FF")});
    rules_.push_back(
        {QRegularExpression{R"(\b\d+(?:\.\d+)?\b)"}, std::move(number)});

    QTextCharFormat comment;
    comment.setForeground(QBrush{color("#4F7555", "#8FBF91")});
    comment.setFontItalic(true);
    rules_.push_back({QRegularExpression{R"(#.*$)"}, std::move(comment)});
  }

protected:
  void highlightBlock(const QString &text) override {
    for (const auto &rule : rules_) {
      auto matches = rule.expression.globalMatch(text);
      while (matches.hasNext()) {
        const auto match = matches.next();
        setFormat(static_cast<int>(match.capturedStart()),
                  static_cast<int>(match.capturedLength()), rule.format);
      }
    }
  }

private:
  struct Rule final {
    QRegularExpression expression;
    QTextCharFormat format;
  };

  std::vector<Rule> rules_;
};

PythonSourceEditor::PythonSourceEditor(QWidget *parent)
    : QPlainTextEdit(parent),
      lineNumberArea_{std::make_unique<LineNumberArea>(this)},
      syntaxHighlighter_{
          std::make_unique<SyntaxHighlighter>(document(), palette())} {
  auto *findShortcut = std::make_unique<QShortcut>(this).release();
  findShortcut->setKeys(
      {QKeySequence{QKeySequence::Find}, QKeySequence{Qt::META | Qt::Key_F}});
  findShortcut->setContext(Qt::WidgetShortcut);
  QObject::connect(findShortcut, &QShortcut::activated, this, [this] {
    bool accepted = false;
    const auto query = QInputDialog::getText(
        this, tr("Find in Python source"), tr("Find"), QLineEdit::Normal,
        textCursor().selectedText().isEmpty() ? searchText_
                                              : textCursor().selectedText(),
        &accepted);
    if (accepted && !query.isEmpty()) {
      searchText_ = query;
      findNext();
    }
  });
  setLineWrapMode(QPlainTextEdit::NoWrap);
  auto editorFont = font();
  editorFont.setFamily("Menlo");
  editorFont.setStyleHint(QFont::Monospace);
  setFont(editorFont);

  QObject::connect(
      this, &QPlainTextEdit::blockCountChanged, this,
      [this](const int blockCount) { updateLineNumberAreaWidth(blockCount); });
  QObject::connect(this, &QPlainTextEdit::updateRequest, this,
                   [this](const QRect &rect, const int verticalDelta) {
                     updateLineNumberArea(rect, verticalDelta);
                   });
  updateLineNumberAreaWidth(blockCount());
}

PythonSourceEditor::~PythonSourceEditor() = default;

void PythonSourceEditor::findNext() {
  if (searchText_.isEmpty() || find(searchText_)) {
    return;
  }
  const auto original = textCursor();
  moveCursor(QTextCursor::Start);
  if (!find(searchText_)) {
    setTextCursor(original);
  }
}

void PythonSourceEditor::unindentSelection() {
  auto cursor = textCursor();
  const auto first = document()->findBlock(cursor.selectionStart());
  const auto last = document()->findBlock(
      cursor.hasSelection() ? cursor.selectionEnd() - 1 : cursor.position());
  const auto lastBlockNumber = last.blockNumber();
  cursor.beginEditBlock();
  for (auto block = first;
       block.isValid() && block.blockNumber() <= lastBlockNumber;
       block = block.next()) {
    const auto line = block.text();
    auto count = 0;
    while (count < 4 && count < line.size() &&
           line.at(count) == QLatin1Char{' '}) {
      ++count;
    }
    cursor.setPosition(block.position());
    cursor.setPosition(block.position() + count, QTextCursor::KeepAnchor);
    cursor.removeSelectedText();
  }
  cursor.endEditBlock();
}

void PythonSourceEditor::keyPressEvent(QKeyEvent *event) {
  if (event->key() == Qt::Key_F3 && event->modifiers() == Qt::NoModifier) {
    findNext();
    return;
  }
  if (event->modifiers() == Qt::MetaModifier) {
    if (event->key() == Qt::Key_C) {
      copy();
      return;
    }
    if (event->key() == Qt::Key_V && !isReadOnly()) {
      paste();
      return;
    }
  }
  if (isReadOnly()) {
    QPlainTextEdit::keyPressEvent(event);
    return;
  }
  if (event->key() == Qt::Key_Backtab &&
      (event->modifiers() == Qt::NoModifier ||
       event->modifiers() == Qt::ShiftModifier)) {
    unindentSelection();
    return;
  }
  if (event->key() == Qt::Key_Tab && event->modifiers() == Qt::NoModifier) {
    auto cursor = textCursor();
    if (!cursor.hasSelection()) {
      insertPlainText(QStringLiteral("    "));
      return;
    }
    const auto first = document()->findBlock(cursor.selectionStart());
    const auto last = document()->findBlock(cursor.selectionEnd() - 1);
    const auto lastBlockNumber = last.blockNumber();
    cursor.beginEditBlock();
    for (auto block = first;
         block.isValid() && block.blockNumber() <= lastBlockNumber;
         block = block.next()) {
      cursor.setPosition(block.position());
      cursor.insertText(QStringLiteral("    "));
    }
    cursor.endEditBlock();
    return;
  }
  QPlainTextEdit::keyPressEvent(event);
}

int PythonSourceEditor::lineNumberAreaWidth() const {
  auto digits = 0;
  for (auto maximumLine = blockCount(); maximumLine >= 10; maximumLine /= 10) {
    ++digits;
  }
  ++digits;
  constexpr auto minimumWidth = 24;
  const auto digitWidth =
      std::max(1, fontMetrics().horizontalAdvance(QLatin1Char{'9'}));
  return std::max(digitWidth + 12, minimumWidth) + (digits - 1) * digitWidth;
}

void PythonSourceEditor::lineNumberAreaPaintEvent(QPaintEvent *event) {
  QPainter painter{lineNumberArea_.get()};
  painter.fillRect(event->rect(), palette().color(QPalette::AlternateBase));
  painter.setPen(palette().color(QPalette::PlaceholderText));

  auto block = firstVisibleBlock();
  auto blockNumber = block.blockNumber();
  auto top = blockBoundingGeometry(block).translated(contentOffset()).top();
  auto bottom = top + blockBoundingRect(block).height();
  while (block.isValid() && top <= event->rect().bottom()) {
    if (block.isVisible() && bottom >= event->rect().top()) {
      const auto lineRectangle = QRect{
          0, qRound(top), lineNumberArea_->width() - 6, fontMetrics().height()};
      painter.drawText(lineRectangle, Qt::AlignRight | Qt::AlignVCenter,
                       QString::number(blockNumber + 1));
    }
    block = block.next();
    ++blockNumber;
    if (block.isValid()) {
      top = bottom;
      bottom = top + blockBoundingRect(block).height();
    }
  }
}

void PythonSourceEditor::updateLineNumberAreaWidth(const int blockCount) {
  static_cast<void>(blockCount);
  const auto width = lineNumberAreaWidth();
  setViewportMargins(width, 0, 0, 0);
  const auto contents = contentsRect();
  lineNumberArea_->setGeometry(
      QRect{contents.left(), contents.top(), width, contents.height()});
}

void PythonSourceEditor::updateLineNumberArea(const QRect &rect,
                                              const int verticalDelta) {
  if (verticalDelta != 0) {
    lineNumberArea_->scroll(0, verticalDelta);
  } else {
    lineNumberArea_->update(0, rect.y(), lineNumberArea_->width(),
                            rect.height());
  }

  if (rect.contains(viewport()->rect())) {
    updateLineNumberAreaWidth(blockCount());
  }
}

void PythonSourceEditor::resizeEvent(QResizeEvent *event) {
  QPlainTextEdit::resizeEvent(event);
  const auto contents = contentsRect();
  lineNumberArea_->setGeometry(QRect{contents.left(), contents.top(),
                                     lineNumberAreaWidth(), contents.height()});
}

} // namespace bte::frontend::internal

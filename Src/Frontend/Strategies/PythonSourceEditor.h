#pragma once

#include <QPlainTextEdit>

#include <memory>

class QPaintEvent;
class QRect;
class QResizeEvent;

namespace bte::frontend::internal {

class PythonSourceEditor final : public QPlainTextEdit {
public:
  explicit PythonSourceEditor(QWidget *parent = nullptr);
  ~PythonSourceEditor() override;

  PythonSourceEditor(const PythonSourceEditor &) = delete;
  PythonSourceEditor &operator=(const PythonSourceEditor &) = delete;
  PythonSourceEditor(PythonSourceEditor &&) = delete;
  PythonSourceEditor &operator=(PythonSourceEditor &&) = delete;

private:
  class LineNumberArea;
  class SyntaxHighlighter;

  [[nodiscard]] int lineNumberAreaWidth() const;
  void lineNumberAreaPaintEvent(QPaintEvent *event);
  void updateLineNumberAreaWidth(int blockCount);
  void updateLineNumberArea(const QRect &rect, int verticalDelta);
  void resizeEvent(QResizeEvent *event) override;

  std::unique_ptr<LineNumberArea> lineNumberArea_;
  std::unique_ptr<SyntaxHighlighter> syntaxHighlighter_;
};

} // namespace bte::frontend::internal

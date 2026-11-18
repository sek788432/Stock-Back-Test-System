#pragma once

#include <QObject>
#include <QString>
#include <QWidget>

#include <filesystem>
#include <memory>

class QFrame;
class QFocusEvent;
class QResizeEvent;

namespace bte::frontend {

class ReplayTab final : public QWidget {
  Q_OBJECT

public:
  explicit ReplayTab(QWidget *parent = nullptr);
  ReplayTab(std::filesystem::path resultStore, std::filesystem::path dataStore,
            QWidget *parent = nullptr);
  ~ReplayTab() override;
  ReplayTab(const ReplayTab &) = delete;
  ReplayTab &operator=(const ReplayTab &) = delete;
  ReplayTab(ReplayTab &&) = delete;
  ReplayTab &operator=(ReplayTab &&) = delete;

  Q_SLOT void openResult(const QString &resultId);
  Q_SLOT void closeResultIfId(const QString &resultId);

protected:
  void focusInEvent(QFocusEvent *event) override;
  void focusOutEvent(QFocusEvent *event) override;
  void resizeEvent(QResizeEvent *event) override;
  void showEvent(QShowEvent *event) override;

private:
  struct State;
  QFrame *focusIndicator_ = nullptr;
  std::unique_ptr<State> state_;
};

} // namespace bte::frontend

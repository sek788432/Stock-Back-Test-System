#pragma once

#include <QMainWindow>
#include <QTabWidget>
#include <QWidget>

class QCloseEvent;

namespace bte::app {

class MainWindow final : public QMainWindow {
public:
  explicit MainWindow(QWidget *parent = nullptr);

protected:
  void closeEvent(QCloseEvent *event) override;

private:
  QTabWidget *tabs_ = nullptr;
};

} // namespace bte::app

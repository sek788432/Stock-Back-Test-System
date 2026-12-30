#pragma once

#include <QMainWindow>
#include <QTabWidget>
#include <QWidget>

namespace bte::app {

class MarketUpdateController;

class MainWindow final : public QMainWindow {
public:
  explicit MainWindow(QWidget *parent = nullptr);

protected:
  void closeEvent(QCloseEvent *event) override;

private:
  QTabWidget *tabs_ = nullptr;
  MarketUpdateController *marketUpdater_ = nullptr;
};

} // namespace bte::app

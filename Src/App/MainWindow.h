#pragma once

#include <QMainWindow>
#include <QTabWidget>
#include <QWidget>

#include <memory>

class QComboBox;
class QLabel;
namespace bte::frontend {
class BacktestTab;
class ExecutionSlot;
class MarketMonitorTab;
class TradingTab;
} // namespace bte::frontend

namespace bte::app {

class MarketUpdateController;

class MainWindow final : public QMainWindow {
public:
  explicit MainWindow(QWidget *parent = nullptr);

protected:
  void closeEvent(QCloseEvent *event) override;

private:
  void configureGapView();
  void configureSnapshotAdoption(
      const std::shared_ptr<frontend::ExecutionSlot> &executionSlot,
      frontend::BacktestTab *backtest, frontend::TradingTab *trading,
      QComboBox *backtestSymbol, QLabel *status);
  void configureMarketUpdates(
      frontend::MarketMonitorTab *marketMonitor,
      frontend::BacktestTab *backtest, frontend::TradingTab *trading,
      QComboBox *backtestSymbol,
      const std::shared_ptr<frontend::ExecutionSlot> &executionSlot);
  QTabWidget *tabs_ = nullptr;
  MarketUpdateController *marketUpdater_ = nullptr;
};

} // namespace bte::app

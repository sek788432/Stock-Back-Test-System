#pragma once

#include <QWidget>
#include <QString>

#include <filesystem>
#include <memory>
#include <string>

class QComboBox;
class QAbstractItemModel;
class QDateEdit;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;
class QDoubleSpinBox;
class QTableWidget;
class QTimer;

namespace bte::bindings {
struct ManualTradingAccount;
}

namespace bte::frontend {

class QtChartsCandlestickView;
class ExecutionSlot;

class ManualTradingTab final : public QWidget {
  Q_OBJECT

public:
  explicit ManualTradingTab(std::filesystem::path dataStore,
                            std::string snapshotId,
                            QWidget *parent = nullptr);
  ManualTradingTab(std::filesystem::path resultStore,
                   std::filesystem::path dataStore, std::string snapshotId,
                   QWidget *parent = nullptr);
  ~ManualTradingTab() override;

  void setSymbolModel(QAbstractItemModel *model);
  void setSelectedSymbol(const QString &symbol);
  void setExecutionSlot(std::shared_ptr<ExecutionSlot> slot);
  [[nodiscard]] bool prepareForShutdown();

public slots:
  void openSavedSession(const QString &resultId);

private:
  struct State;
  void loadSelectedDate();
  void loadRandomDay();
  void beginLoad(bool randomDay);
  void onLoaded();
  void advanceOneBar();
  void endSession();
  void saveSession();
  void discardSession();
  void revealSessionDate();
  void beginNewSession();
  void showSessions();
  void pausePlayback();
  void submitBuy();
  void submitClose();
  void submitProtection();
  void removeProtection();
  void updateStatus();
  void updateAccountSummary();
  [[nodiscard]] QString historyTimeLabel(std::size_t barIndex) const;
  void appendEquityPoint(const bte::bindings::ManualTradingAccount &account);

  std::unique_ptr<State> state_;
};

} // namespace bte::frontend

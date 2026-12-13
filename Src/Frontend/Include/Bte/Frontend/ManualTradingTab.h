#pragma once

#include <QString>
#include <QWidget>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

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
struct ManualIndicatorPoint;
enum class ManualIndicatorId : std::uint8_t;
struct ManualTradingSessionReview;
} // namespace bte::bindings

namespace bte::results {
struct ManualTradingRecord;
} // namespace bte::results

namespace bte::frontend {

class QtChartsCandlestickView;
class ExecutionSlot;

class ManualTradingTab final : public QWidget {
  Q_OBJECT

public:
  explicit ManualTradingTab(std::filesystem::path dataStore,
                            std::string snapshotId, QWidget *parent = nullptr);
  ManualTradingTab(std::filesystem::path resultStore,
                   std::filesystem::path dataStore, std::string snapshotId,
                   QWidget *parent = nullptr);
  ~ManualTradingTab() override;
  ManualTradingTab(const ManualTradingTab &) = delete;
  ManualTradingTab &operator=(const ManualTradingTab &) = delete;
  ManualTradingTab(ManualTradingTab &&) = delete;
  ManualTradingTab &operator=(ManualTradingTab &&) = delete;

  void setSymbolModel(QAbstractItemModel *model);
  void setSelectedSymbol(const QString &symbol);
  void setExecutionSlot(std::shared_ptr<ExecutionSlot> slot);
  [[nodiscard]] bool prepareForShutdown();

  void openSavedSession(const QString &resultId);

private:
  struct State;
  void cancelWorkingOrder();
  void
  displaySessionReview(const QString &resultId,
                       const bte::bindings::ManualTradingSessionReview &review);
  void
  displayReviewHistory(const bte::bindings::ManualTradingSessionReview &review);
  void appendReviewedClose(
      const std::vector<bte::results::ManualTradingRecord> &records,
      std::size_t recordIndex, const QString &entryTime,
      std::int64_t realizedBefore);
  void applyProtectionDrop(bool isStopLoss, double price);
  void configureIndicatorMenu();
  void disableIndicator(bte::bindings::ManualIndicatorId indicatorId);
  void displayIndicator(
      bte::bindings::ManualIndicatorId indicatorId,
      const std::vector<bte::bindings::ManualIndicatorPoint> &indicatorPoints);
  void connectWorkspaceControls();
  void advanceIndicators(std::size_t currentBarIndex);
  void appendExecutionHistory(const bte::bindings::ManualTradingAccount &before,
                              const bte::bindings::ManualTradingAccount &after);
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

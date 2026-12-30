#pragma once

#include <QString>
#include <QWidget>

#include <QObject>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

class QAbstractItemModel;

namespace bte::bindings {
struct TradingAccount;
struct TradingIndicatorPoint;
enum class TradingIndicatorId : std::uint8_t;
struct TradingSessionReview;
} // namespace bte::bindings

namespace bte::results {
struct TradingRecord;
} // namespace bte::results

namespace bte::frontend {

class ExecutionSlot;

class TradingTab final : public QWidget {
  Q_OBJECT

public:
  explicit TradingTab(std::filesystem::path dataStore, std::string snapshotId,
                      QWidget *parent = nullptr);
  TradingTab(std::filesystem::path resultStore, std::filesystem::path dataStore,
             std::string snapshotId, QWidget *parent = nullptr);
  ~TradingTab() override;
  TradingTab(const TradingTab &) = delete;
  TradingTab &operator=(const TradingTab &) = delete;
  TradingTab(TradingTab &&) = delete;
  TradingTab &operator=(TradingTab &&) = delete;

  void setSymbolModel(QAbstractItemModel *model);
  void setSelectedSymbol(const QString &symbol);
  void setDataSnapshot(const QString &snapshotId);
  void setExecutionSlot(std::shared_ptr<ExecutionSlot> slot);
  [[nodiscard]] bool prepareForShutdown();

  void openSavedSession(const QString &resultId);

private:
  struct State;
  void cancelWorkingOrder();
  void displaySessionReview(const QString &resultId,
                            const bte::bindings::TradingSessionReview &review);
  void displayReviewHistory(const bte::bindings::TradingSessionReview &review);
  void
  appendReviewedClose(const std::vector<bte::results::TradingRecord> &records,
                      std::size_t recordIndex, const QString &entryTime,
                      std::int64_t realizedBefore);
  void applyProtectionDrop(bool isStopLoss, double price);
  void configureIndicatorMenu();
  void disableIndicator(bte::bindings::TradingIndicatorId indicatorId);
  void displayIndicator(
      bte::bindings::TradingIndicatorId indicatorId,
      const std::vector<bte::bindings::TradingIndicatorPoint> &indicatorPoints);
  void connectWorkspaceControls();
  void advanceIndicators(std::size_t currentBarIndex);
  void appendExecutionHistory(const bte::bindings::TradingAccount &before,
                              const bte::bindings::TradingAccount &after);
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
  void submitEntry(bool isShort);
  void submitClose();
  void submitProtection();
  void removeProtection();
  void updateStatus();
  void updateAccountSummary();
  [[nodiscard]] QString historyTimeLabel(std::size_t barIndex) const;
  void appendEquityPoint(const bte::bindings::TradingAccount &account);

  std::unique_ptr<State> state_;
};

} // namespace bte::frontend

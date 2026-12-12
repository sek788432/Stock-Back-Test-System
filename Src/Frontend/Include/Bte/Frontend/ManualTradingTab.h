#pragma once

#include <QWidget>
#include <QStringList>

#include <filesystem>
#include <memory>
#include <string>

class QComboBox;
class QDateEdit;
class QLabel;
class QPushButton;
class QTimer;

namespace bte::frontend {

class QtChartsCandlestickView;

class ManualTradingTab final : public QWidget {
  Q_OBJECT

public:
  explicit ManualTradingTab(std::filesystem::path dataStore,
                            std::string snapshotId,
                            QWidget *parent = nullptr);
  ~ManualTradingTab() override;

  void setSymbols(const QStringList &symbols);
  void setSelectedSymbol(const QString &symbol);

private:
  struct State;
  void loadSelectedDate();
  void loadRandomDay();
  void beginLoad(bool randomDay);
  void onLoaded();
  void advanceOneBar();
  void updateStatus();

  std::unique_ptr<State> state_;
};

} // namespace bte::frontend

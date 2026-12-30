#pragma once

#include <QObject>
#include <QString>
#include <QWidget>

#include <memory>

namespace bte::frontend {

class MarketMonitorTab final : public QWidget {
  Q_OBJECT

public:
  explicit MarketMonitorTab(QWidget *parent = nullptr);
  MarketMonitorTab(bool platformSupported, QWidget *parent = nullptr);
  ~MarketMonitorTab() override;
  MarketMonitorTab(const MarketMonitorTab &) = delete;
  MarketMonitorTab &operator=(const MarketMonitorTab &) = delete;
  MarketMonitorTab(MarketMonitorTab &&) = delete;
  MarketMonitorTab &operator=(MarketMonitorTab &&) = delete;

  void setPythonExecutablePath(const QString &path);
  void setScriptPath(const QString &path);
  void setBarInterval(const QString &interval);
  void setTerminationTimeoutMs(int milliseconds);
  void stopMonitoring();
  [[nodiscard]] bool prepareForShutdown();
  [[nodiscard]] static bool defaultPlatformSupported() noexcept;

private:
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bte::frontend

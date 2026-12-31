#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>

class QProcess;

namespace bte::app {

class MarketUpdateController final : public QObject {
  Q_OBJECT
public:
  MarketUpdateController(QString python, QString root, QString database,
                         QString store, QString builder,
                         QObject *parent = nullptr);
  ~MarketUpdateController() override;
  MarketUpdateController(const MarketUpdateController &) = delete;
  MarketUpdateController &operator=(const MarketUpdateController &) = delete;
  MarketUpdateController(MarketUpdateController &&) = delete;
  MarketUpdateController &operator=(MarketUpdateController &&) = delete;
  void start();
  void stop();

signals:
  void snapshotReady(const QString &snapshotId);
  void symbolProgress(const QString &symbol, const QString &history,
                      const QString &recent);
  void statusChanged(const QString &status);

private:
  void beginUpdate();
  void readOutput();
  void consumeLine(const QByteArray &line);
  QString python_;
  QString root_;
  QString database_;
  QString store_;
  QString builder_;
  QByteArray buffer_;
  QProcess *process_ = nullptr;
  QTimer *timer_ = nullptr;
};

} // namespace bte::app

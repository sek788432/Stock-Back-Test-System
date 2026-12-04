#pragma once

#include "Bte/Bindings/ResultCatalogSnapshot.h"

#include <QAbstractTableModel>
#include <QDate>
#include <QSortFilterProxyModel>
#include <QString>
#include <QStringList>

#include <vector>

namespace bte::frontend {

class ResultCatalogModel final : public QAbstractTableModel {
public:
  enum Column : int { name, savedUtc, resultId, status, availability, count };
  static constexpr int unknownStatusFilterValue =
      static_cast<int>(bindings::ResultRunStatus::incomplete) + 1;
  enum Role : int {
    resultIdRole = Qt::UserRole,
    savedUtcMillisRole = Qt::UserRole + 1,
    availableRole = Qt::UserRole + 2,
    statusRole = Qt::UserRole + 3,
    strategyIdRole = Qt::UserRole + 4,
    universeRole = Qt::UserRole + 5,
    timeframeRole = Qt::UserRole + 6,
    runRangeStartUtcMillisRole = Qt::UserRole + 7,
    runRangeEndUtcMillisRole = Qt::UserRole + 8,
  };

  explicit ResultCatalogModel(QObject *parent = nullptr);

  [[nodiscard]] int
  rowCount(const QModelIndex &parent = QModelIndex{}) const override;
  [[nodiscard]] int
  columnCount(const QModelIndex &parent = QModelIndex{}) const override;
  [[nodiscard]] QVariant data(const QModelIndex &index,
                              int role = Qt::DisplayRole) const override;
  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role = Qt::DisplayRole) const override;

  void setEntries(std::vector<bindings::ResultCatalogEntry> entries);

private:
  std::vector<bindings::ResultCatalogEntry> entries_;
};

class ResultCatalogProxyModel final : public QSortFilterProxyModel {
public:
  explicit ResultCatalogProxyModel(QObject *parent = nullptr);

  void setSearchText(QString searchText);
  void setStatusFilter(int status);
  void setStrategyFilter(QString strategyId);
  void setUniverseFilter(QString symbol);
  void setTimeframeFilter(QString timeframe);
  void setDateRangeFilter(bool enabled, QDate fromDate, QDate toDate);
  void setRunDateRangeFilter(bool enabled, QDate fromDate, QDate toDate);

protected:
  [[nodiscard]] bool
  filterAcceptsRow(int sourceRow,
                   const QModelIndex &sourceParent) const override;

private:
  QString searchText_;
  int statusFilter_ = -1;
  QString strategyFilter_;
  QString universeFilter_;
  QString timeframeFilter_;
  bool dateRangeEnabled_ = false;
  QDate fromDate_;
  QDate toDate_;
  bool runDateRangeEnabled_ = false;
  QDate runFromDate_;
  QDate runToDate_;
};

} // namespace bte::frontend

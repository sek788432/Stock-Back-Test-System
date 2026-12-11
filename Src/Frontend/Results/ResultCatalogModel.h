#pragma once

#include "Bte/Bindings/ResultCatalogSnapshot.h"

#include <QAbstractTableModel>
#include <QDate>
#include <QObject>
#include <QSortFilterProxyModel>
#include <QString>
#if defined(__linux__)
#include <QVariant>
#endif
#include <QtCore/Qt>

#include <cstdint>
#include <vector>

namespace bte::frontend {

class ResultCatalogModel final : public QAbstractTableModel {
public:
  enum class Column : std::uint8_t {
    name,
    savedUtc,
    resultId,
    status,
    availability,
    count
  };
  static constexpr int unknownStatusFilterValue =
      static_cast<int>(bindings::ResultRunStatus::incomplete) + 1;
  enum class Role : std::uint16_t {
    resultId = Qt::UserRole,
    savedUtcMillis = Qt::UserRole + 1,
    available = Qt::UserRole + 2,
    status = Qt::UserRole + 3,
    strategyId = Qt::UserRole + 4,
    universe = Qt::UserRole + 5,
    timeframe = Qt::UserRole + 6,
    runRangeStartUtcMillis = Qt::UserRole + 7,
    runRangeEndUtcMillis = Qt::UserRole + 8,
  };
  static constexpr int resultIdRole = static_cast<int>(Role::resultId);
  static constexpr int savedUtcMillisRole =
      static_cast<int>(Role::savedUtcMillis);
  static constexpr int availableRole = static_cast<int>(Role::available);
  static constexpr int statusRole = static_cast<int>(Role::status);
  static constexpr int strategyIdRole = static_cast<int>(Role::strategyId);
  static constexpr int universeRole = static_cast<int>(Role::universe);
  static constexpr int timeframeRole = static_cast<int>(Role::timeframe);
  static constexpr int runRangeStartUtcMillisRole =
      static_cast<int>(Role::runRangeStartUtcMillis);
  static constexpr int runRangeEndUtcMillisRole =
      static_cast<int>(Role::runRangeEndUtcMillis);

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

#pragma once

#include "Bte/Bindings/ResultCatalogSnapshot.h"

#include <QAbstractTableModel>
#include <QDate>
#include <QSortFilterProxyModel>
#include <QString>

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
  void setDateRangeFilter(bool enabled, QDate fromDate, QDate toDate);

protected:
  [[nodiscard]] bool
  filterAcceptsRow(int sourceRow,
                   const QModelIndex &sourceParent) const override;

private:
  QString searchText_;
  int statusFilter_ = -1;
  bool dateRangeEnabled_ = false;
  QDate fromDate_;
  QDate toDate_;
};

} // namespace bte::frontend

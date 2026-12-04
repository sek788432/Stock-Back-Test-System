#include "ResultCatalogModel.h"

#include <QDateTime>
#include <QTimeZone>
#include <QVariant>

#include <algorithm> // IWYU pragma: keep
#include <cstddef>
#include <cstdint>
#include <ranges>
#include <utility>

namespace bte::frontend {
namespace {

QString statusText(const bindings::ResultRunStatus status) {
  switch (status) {
  case bindings::ResultRunStatus::running:
    return ResultCatalogModel::tr("Running");
  case bindings::ResultRunStatus::completed:
    return ResultCatalogModel::tr("Completed");
  case bindings::ResultRunStatus::failed:
    return ResultCatalogModel::tr("Failed");
  case bindings::ResultRunStatus::canceled:
    return ResultCatalogModel::tr("Canceled");
  case bindings::ResultRunStatus::interrupted:
    return ResultCatalogModel::tr("Interrupted");
  case bindings::ResultRunStatus::incomplete:
    return ResultCatalogModel::tr("Incomplete");
  }
  return ResultCatalogModel::tr("Unknown");
}

bool sameEntry(const bindings::ResultCatalogEntry &left,
               const bindings::ResultCatalogEntry &right) {
  return left.resultId == right.resultId &&
         left.displayName == right.displayName &&
         left.canonicalResultHash == right.canonicalResultHash &&
         left.status == right.status &&
         left.savedUtcMillis == right.savedUtcMillis &&
         left.available == right.available &&
         left.unavailableReason == right.unavailableReason;
}

QString displayName(const bindings::ResultCatalogEntry &entry) {
  return entry.displayName.empty() ? QString::fromStdString(entry.resultId)
                                   : QString::fromStdString(entry.displayName);
}

} // namespace

ResultCatalogModel::ResultCatalogModel(QObject *parent)
    : QAbstractTableModel{parent} {}

int ResultCatalogModel::rowCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : static_cast<int>(entries_.size());
}

int ResultCatalogModel::columnCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : Column::count;
}

QVariant ResultCatalogModel::data(const QModelIndex &index,
                                  const int role) const {
  if (!index.isValid() || index.row() < 0 ||
      index.row() >= static_cast<int>(entries_.size()) || index.column() < 0 ||
      index.column() >= Column::count) {
    return {};
  }
  const auto &entry = entries_.at(static_cast<std::size_t>(index.row()));
  if (role == resultIdRole) {
    return QString::fromStdString(entry.resultId);
  }
  if (role == savedUtcMillisRole) {
    return entry.savedUtcMillis;
  }
  if (role == availableRole) {
    return entry.available;
  }
  if (role == statusRole) {
    return entry.available ? static_cast<int>(entry.status)
                           : unknownStatusFilterValue;
  }
  if (role == Qt::ToolTipRole && index.column() == Column::resultId) {
    return QString::fromStdString(entry.resultId);
  }
  if (role != Qt::DisplayRole) {
    return {};
  }

  switch (index.column()) {
  case Column::name:
    return displayName(entry);
  case Column::savedUtc:
    return entry.available ? QDateTime::fromMSecsSinceEpoch(
                                 entry.savedUtcMillis, QTimeZone::UTC)
                                 .toString(Qt::ISODate)
                           : ResultCatalogModel::tr("—");
  case Column::resultId:
    return QString::fromStdString(entry.resultId);
  case Column::status:
    return entry.available ? statusText(entry.status)
                           : ResultCatalogModel::tr("Unknown");
  case Column::availability:
    return entry.available
               ? ResultCatalogModel::tr("Available")
               : ResultCatalogModel::tr("Unavailable — %1")
                     .arg(QString::fromStdString(entry.unavailableReason));
  case Column::count:
    break;
  }
  return {};
}

QVariant ResultCatalogModel::headerData(const int section,
                                        const Qt::Orientation orientation,
                                        const int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
    return {};
  }
  switch (section) {
  case Column::name:
    return tr("Name");
  case Column::savedUtc:
    return tr("Saved (UTC)");
  case Column::resultId:
    return tr("Result ID");
  case Column::status:
    return tr("Status");
  case Column::availability:
    return tr("Availability");
  default:
    return {};
  }
}

void ResultCatalogModel::setEntries(
    std::vector<bindings::ResultCatalogEntry> entries) {
  if (entries_.size() == entries.size() &&
      std::ranges::equal(entries_, entries, sameEntry)) {
    return;
  }
  beginResetModel();
  entries_ = std::move(entries);
  endResetModel();
}

ResultCatalogProxyModel::ResultCatalogProxyModel(QObject *parent)
    : QSortFilterProxyModel{parent} {
  setDynamicSortFilter(true);
}

void ResultCatalogProxyModel::setSearchText(QString searchText) {
  searchText_ = std::move(searchText).trimmed();
  invalidateFilter();
}

void ResultCatalogProxyModel::setStatusFilter(const int status) {
  statusFilter_ = status;
  invalidateFilter();
}

void ResultCatalogProxyModel::setDateRangeFilter(const bool enabled,
                                                 QDate fromDate, QDate toDate) {
  dateRangeEnabled_ = enabled;
  fromDate_ = fromDate;
  toDate_ = toDate;
  invalidateFilter();
}

bool ResultCatalogProxyModel::filterAcceptsRow(
    const int sourceRow, const QModelIndex &sourceParent) const {
  const auto nameIndex = sourceModel()->index(
      sourceRow, ResultCatalogModel::Column::name, sourceParent);
  if (!searchText_.isEmpty()) {
    const auto name = nameIndex.data(Qt::DisplayRole).toString();
    const auto id = nameIndex.data(ResultCatalogModel::resultIdRole).toString();
    if (!name.contains(searchText_, Qt::CaseInsensitive) &&
        !id.contains(searchText_, Qt::CaseInsensitive)) {
      return false;
    }
  }
  if (statusFilter_ >= 0 &&
      nameIndex.data(ResultCatalogModel::statusRole).toInt() != statusFilter_) {
    return false;
  }
  if (dateRangeEnabled_) {
    const auto savedMillis =
        nameIndex.data(ResultCatalogModel::savedUtcMillisRole).toLongLong();
    const auto available =
        nameIndex.data(ResultCatalogModel::availableRole).toBool();
    if (!available || !fromDate_.isValid() || !toDate_.isValid() ||
        fromDate_ > toDate_) {
      return false;
    }
    const auto savedDate =
        QDateTime::fromMSecsSinceEpoch(savedMillis, QTimeZone::UTC).date();
    if (savedDate < fromDate_ || savedDate > toDate_) {
      return false;
    }
  }
  return true;
}

} // namespace bte::frontend

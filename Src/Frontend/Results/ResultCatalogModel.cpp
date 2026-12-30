#include "ResultCatalogModel.h"

#include <QList>
#include <QTimeZone>
#include <QVariant>
#include <QtCore/qcontainerfwd.h>
#include <QtCore/qtversionchecks.h>
#include <QtGlobal>

#include <algorithm> // IWYU pragma: keep
#if defined(__linux__)
#include <compare>
#endif
#include <cstddef>
#if defined(__linux__)
#include <functional>
#endif
#include <string>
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
         left.unavailableReason == right.unavailableReason &&
         left.strategyId == right.strategyId &&
         left.universe == right.universe && left.timeframe == right.timeframe &&
         left.runRangeStartUtcMillis == right.runRangeStartUtcMillis &&
         left.runRangeEndUtcMillis == right.runRangeEndUtcMillis;
}

QString displayName(const bindings::ResultCatalogEntry &entry) {
  if (entry.strategyId == "manual-trading") {
    return ResultCatalogModel::tr("Simulated Trading Session");
  }
  return entry.displayName.empty() ? QString::fromStdString(entry.resultId)
                                   : QString::fromStdString(entry.displayName);
}

QVariant roleValue(const bindings::ResultCatalogEntry &entry, const int role) {
  switch (role) {
  case ResultCatalogModel::resultIdRole: {
    return QString::fromStdString(entry.resultId);
  }
  case ResultCatalogModel::savedUtcMillisRole: {
    return QVariant::fromValue(qlonglong{entry.savedUtcMillis});
  }
  case ResultCatalogModel::availableRole: {
    return entry.available;
  }
  case ResultCatalogModel::statusRole: {
    return entry.available ? static_cast<int>(entry.status)
                           : ResultCatalogModel::unknownStatusFilterValue;
  }
  case ResultCatalogModel::strategyIdRole: {
    return entry.available ? QString::fromStdString(entry.strategyId)
                           : QString{};
  }
  case ResultCatalogModel::universeRole: {
    QStringList symbols;
    if (entry.available) {
      symbols.reserve(static_cast<qsizetype>(entry.universe.size()));
      for (const auto &symbol : entry.universe) {
        symbols.push_back(QString::fromStdString(symbol));
      }
    }
    return symbols;
  }
  case ResultCatalogModel::timeframeRole: {
    return entry.available ? QString::fromStdString(entry.timeframe)
                           : QString{};
  }
  case ResultCatalogModel::runRangeStartUtcMillisRole: {
    return QVariant::fromValue(
        qlonglong{entry.available && entry.strategyId != "manual-trading"
                      ? entry.runRangeStartUtcMillis
                      : 0});
  }
  case ResultCatalogModel::runRangeEndUtcMillisRole: {
    return QVariant::fromValue(
        qlonglong{entry.available && entry.strategyId != "manual-trading"
                      ? entry.runRangeEndUtcMillis
                      : 0});
  }
  default:
    return {};
  }
}

QVariant displayValue(const bindings::ResultCatalogEntry &entry,
                      const ResultCatalogModel::Column column) {
  switch (column) {
  case ResultCatalogModel::Column::name:
    return displayName(entry);
  case ResultCatalogModel::Column::savedUtc:
    return entry.available ? QDateTime::fromMSecsSinceEpoch(
                                 entry.savedUtcMillis, QTimeZone::UTC)
                                 .toString(Qt::ISODate)
                           : ResultCatalogModel::tr("—");
  case ResultCatalogModel::Column::resultId:
    return QString::fromStdString(entry.resultId);
  case ResultCatalogModel::Column::status:
    return entry.available ? statusText(entry.status)
                           : ResultCatalogModel::tr("Unknown");
  case ResultCatalogModel::Column::availability:
    return entry.available
               ? ResultCatalogModel::tr("Available")
               : ResultCatalogModel::tr("Unavailable — %1")
                     .arg(QString::fromStdString(entry.unavailableReason));
  case ResultCatalogModel::Column::count:
    return {};
  }
  return {};
}

bool matchesSearch(const QModelIndex &index, const QString &searchText) {
  if (searchText.isEmpty()) {
    return true;
  }
  const auto name = index.data(Qt::DisplayRole).toString();
  const auto resultId = index.data(ResultCatalogModel::resultIdRole).toString();
  return name.contains(searchText, Qt::CaseInsensitive) ||
         resultId.contains(searchText, Qt::CaseInsensitive);
}

bool matchesStatusFilter(const QModelIndex &index, const int statusFilter) {
  return statusFilter < 0 ||
         index.data(ResultCatalogModel::statusRole).toInt() == statusFilter;
}

bool matchesStrategyFilter(const QModelIndex &index,
                           const QString &strategyFilter) {
  return strategyFilter.isEmpty() ||
         index.data(ResultCatalogModel::strategyIdRole).toString() ==
             strategyFilter;
}

bool matchesUniverseFilter(const QModelIndex &index,
                           const QString &universeFilter) {
  if (universeFilter.isEmpty()) {
    return true;
  }
  const auto symbols =
      index.data(ResultCatalogModel::universeRole).toStringList();
  return std::ranges::any_of(symbols, [&universeFilter](const QString &symbol) {
    return symbol.contains(universeFilter, Qt::CaseInsensitive);
  });
}

bool matchesTimeframeFilter(const QModelIndex &index,
                            const QString &timeframeFilter) {
  return timeframeFilter.isEmpty() ||
         index.data(ResultCatalogModel::timeframeRole).toString() ==
             timeframeFilter;
}

bool matchesSavedDateRangeFilter(const QModelIndex &index, const bool enabled,
                                 const QDate fromDate, const QDate toDate) {
  if (!enabled) {
    return true;
  }
  if (!index.data(ResultCatalogModel::availableRole).toBool() ||
      !fromDate.isValid() || !toDate.isValid() || fromDate > toDate) {
    return false;
  }
  const auto savedMillis =
      index.data(ResultCatalogModel::savedUtcMillisRole).toLongLong();
  const auto savedDate =
      QDateTime::fromMSecsSinceEpoch(savedMillis, QTimeZone::UTC).date();
  return savedDate >= fromDate && savedDate <= toDate;
}

bool matchesRunDateRangeFilter(const QModelIndex &index, const bool enabled,
                               const QDate fromDate, const QDate toDate) {
  if (!enabled) {
    return true;
  }
  if (!index.data(ResultCatalogModel::availableRole).toBool() ||
      !fromDate.isValid() || !toDate.isValid() || fromDate > toDate) {
    return false;
  }
  const auto startMillis =
      index.data(ResultCatalogModel::runRangeStartUtcMillisRole).toLongLong();
  const auto endMillis =
      index.data(ResultCatalogModel::runRangeEndUtcMillisRole).toLongLong();
  if (startMillis >= endMillis) {
    return false;
  }
  const auto startDate =
      QDateTime::fromMSecsSinceEpoch(startMillis, QTimeZone::UTC).date();
  const auto lastIncludedDate =
      QDateTime::fromMSecsSinceEpoch(endMillis - 1, QTimeZone::UTC).date();
  return startDate <= toDate && lastIncludedDate >= fromDate;
}

} // namespace

ResultCatalogModel::ResultCatalogModel(QObject *parent)
    : QAbstractTableModel{parent} {}

int ResultCatalogModel::rowCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : static_cast<int>(entries_.size());
}

int ResultCatalogModel::columnCount(const QModelIndex &parent) const {
  return parent.isValid() ? 0 : static_cast<int>(Column::count);
}

QVariant ResultCatalogModel::data(const QModelIndex &index,
                                  const int role) const {
  if (!index.isValid() || index.row() < 0 ||
      index.row() >= static_cast<int>(entries_.size()) || index.column() < 0 ||
      index.column() >= static_cast<int>(Column::count)) {
    return {};
  }
  const auto &entry = entries_.at(static_cast<std::size_t>(index.row()));
  if (role == Qt::ToolTipRole &&
      index.column() == static_cast<int>(Column::resultId)) {
    return QString::fromStdString(entry.resultId);
  }
  if (role == Qt::DisplayRole) {
    return displayValue(entry, static_cast<Column>(index.column()));
  }
  return roleValue(entry, role);
}

QVariant ResultCatalogModel::headerData(const int section,
                                        const Qt::Orientation orientation,
                                        const int role) const {
  if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
    return {};
  }
  switch (static_cast<Column>(section)) {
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
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  searchText_ = std::move(searchText).trimmed();
  endFilterChange(Direction::Rows);
#else
  searchText_ = std::move(searchText).trimmed();
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setStatusFilter(const int status) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  statusFilter_ = status;
  endFilterChange(Direction::Rows);
#else
  statusFilter_ = status;
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setStrategyFilter(QString strategyId) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  strategyFilter_ = std::move(strategyId);
  endFilterChange(Direction::Rows);
#else
  strategyFilter_ = std::move(strategyId);
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setUniverseFilter(QString symbol) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  universeFilter_ = std::move(symbol).trimmed();
  endFilterChange(Direction::Rows);
#else
  universeFilter_ = std::move(symbol).trimmed();
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setTimeframeFilter(QString timeframe) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  timeframeFilter_ = std::move(timeframe);
  endFilterChange(Direction::Rows);
#else
  timeframeFilter_ = std::move(timeframe);
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setDateRangeFilter(const bool enabled,
                                                 QDate fromDate, QDate toDate) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  dateRangeEnabled_ = enabled;
  fromDate_ = fromDate;
  toDate_ = toDate;
  endFilterChange(Direction::Rows);
#else
  dateRangeEnabled_ = enabled;
  fromDate_ = fromDate;
  toDate_ = toDate;
  invalidateFilter();
#endif
}

void ResultCatalogProxyModel::setRunDateRangeFilter(const bool enabled,
                                                    QDate fromDate,
                                                    QDate toDate) {
#if defined(QT_VERSION) && QT_VERSION >= 0x060a00
  beginFilterChange();
  runDateRangeEnabled_ = enabled;
  runFromDate_ = fromDate;
  runToDate_ = toDate;
  endFilterChange(Direction::Rows);
#else
  runDateRangeEnabled_ = enabled;
  runFromDate_ = fromDate;
  runToDate_ = toDate;
  invalidateFilter();
#endif
}

bool ResultCatalogProxyModel::filterAcceptsRow(
    const int sourceRow, const QModelIndex &sourceParent) const {
  const auto nameIndex = sourceModel()->index(
      sourceRow, static_cast<int>(ResultCatalogModel::Column::name),
      sourceParent);
  return matchesSearch(nameIndex, searchText_) &&
         matchesStatusFilter(nameIndex, statusFilter_) &&
         matchesStrategyFilter(nameIndex, strategyFilter_) &&
         matchesUniverseFilter(nameIndex, universeFilter_) &&
         matchesTimeframeFilter(nameIndex, timeframeFilter_) &&
         matchesSavedDateRangeFilter(nameIndex, dateRangeEnabled_, fromDate_,
                                     toDate_) &&
         matchesRunDateRangeFilter(nameIndex, runDateRangeEnabled_,
                                   runFromDate_, runToDate_);
}

} // namespace bte::frontend

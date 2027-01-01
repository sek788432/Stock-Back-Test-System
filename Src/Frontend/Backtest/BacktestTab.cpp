#include "Bte/Frontend/BacktestTab.h"
#include "Bte/Frontend/ExecutionSlot.h"
#include <QtCore/qjsonvalue.h>

#include "BacktestSnapshotSummaryWorker.h"
#include "DesktopTabStyle.h"
#include "ResultRecoveryNoticeLabel.h"
#include "SymbolPicker.h"

#include "Bte/Bindings/BacktestSessionVm.h"
#include "Bte/Core/Digest.h"
#include "Bte/Indicators/StreamingIndicator.h"
#include "Bte/Strategy/SelectableStrategy.h"

// IWYU pragma: no_include "Bte/Results/ResultStore.h"

#include <QAbstractItemView>
#include <QCalendarWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDateEdit>
#include <QDateTime>
#include <QDebug>
#include <QDoubleSpinBox>
#include <QFont>
#include <QFuture> // IWYU pragma: keep
#include <QFutureWatcher>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonObject>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QList>
#include <QLocale>
#include <QMessageBox>
#include <QObject>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSizePolicy>
#include <QStandardPaths>
#include <QString>
#include <QStyle>
#include <QTableView>
#include <QToolButton>
#include <QVariant>
#include <QtConcurrentRun>
#include <QtCore/Qt>
#include <QtCore/qabstractitemmodel.h>
#include <QtCore/qbytearray.h>
#include <QtCore/qchar.h>
#include <QtCore/qjsondocument.h>
#include <QtCore/qtenvironmentvariables.h>
#include <QtCore/qtimezone.h>
#include <QtGlobal>
#include <QtGui/qkeysequence.h>
#include <algorithm>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>       // IWYU pragma: keep
#include <type_traits> // IWYU pragma: keep
#include <utility>
#include <vector>

namespace bte::frontend {
namespace {

constexpr auto yearSelectorMinimumWidth = 96;

QString displayStrategyDiagnostic(const std::string &message) {
  const auto raw = QByteArray::fromStdString(message);
  const auto document = QJsonDocument::fromJson(raw);
  const auto object = document.object();
  const auto stream = object.value(QStringLiteral("message")).toString();
  const auto fields = object.value(QStringLiteral("fields")).toObject();
  if (object.value(QStringLiteral("hook")).toString() !=
          QStringLiteral("worker") ||
      (stream != QStringLiteral("stdout") &&
       stream != QStringLiteral("stderr")) ||
      !fields.value(QStringLiteral("base64")).isString()) {
    return QString::fromUtf8(raw);
  }
  const auto encoded =
      fields.value(QStringLiteral("base64")).toString().toLatin1();
  const auto decoded = QByteArray::fromBase64Encoding(
      encoded, QByteArray::AbortOnBase64DecodingErrors);
  if (!decoded) {
    return QString::fromUtf8(raw);
  }
  auto text =
      stream + QStringLiteral(":\n") + QString::fromUtf8(decoded.decoded);
  const auto omitted = fields.value(QStringLiteral("omittedBytes")).toString();
  if (!omitted.isEmpty() && omitted != QStringLiteral("0")) {
    text += QObject::tr("\n[%1 output bytes omitted]").arg(omitted);
  }
  return text;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters): distinct Qt fields
QLabel *makeLabel(const QString &text, const QString &objectName,
                  QWidget *parent) {
  auto label = std::make_unique<QLabel>(text, parent);
  label->setObjectName(objectName);
  label->setAccessibleName(text);
  return label.release();
}

void setLabelText(QLabel *label, const QString &text) {
  label->setText(text);
  label->setAccessibleName(text);
}

void setActionEmphasis(QPushButton &button, const QString &emphasis) {
  if (button.property("actionEmphasis").toString() == emphasis) {
    return;
  }
  button.setProperty("actionEmphasis", emphasis);
  button.style()->unpolish(&button);
  button.style()->polish(&button);
  button.update();
}

enum class SummaryEmphasis : std::uint8_t { primary, secondary };

void setSummaryEmphasis(QLabel &label, const SummaryEmphasis emphasis,
                        const QString &accessibleDescription) {
  const auto property = emphasis == SummaryEmphasis::primary
                            ? QStringLiteral("primary")
                            : QStringLiteral("secondary");
  if (label.property("summaryEmphasis").toString() != property) {
    label.setProperty("summaryEmphasis", property);
    label.style()->unpolish(&label);
    label.style()->polish(&label);
    label.update();
  }
  label.setAccessibleDescription(accessibleDescription);
}

void showDiagnostics(QGroupBox &disclosure, QPlainTextEdit &editor,
                     const QString &text) {
  editor.setPlainText(text);
  editor.setVisible(false);
  const auto available = !text.trimmed().isEmpty();
  disclosure.setTitle(available ? QObject::tr("Diagnostics available")
                                : QObject::tr("Diagnostics"));
  disclosure.setAccessibleName(
      available ? QObject::tr("Backtest diagnostics available")
                : QObject::tr("Backtest diagnostics"));
  disclosure.setChecked(false);
  disclosure.setVisible(available);
}

void addYearSelector(QDateEdit *dateEdit, const QString &objectName) {
  auto *calendar = dateEdit->calendarWidget();
  auto *yearButton =
      calendar->findChild<QToolButton *>("qt_calendar_yearbutton");
  auto *navigationBar =
      yearButton == nullptr ? nullptr : yearButton->parentWidget();
  auto *navigationLayout =
      navigationBar == nullptr
          ? nullptr
          : qobject_cast<QHBoxLayout *>(navigationBar->layout());
  if (yearButton != nullptr && navigationLayout != nullptr) {
    auto yearSelector = std::make_unique<QComboBox>(navigationBar);
    yearSelector->setObjectName(objectName);
    yearSelector->setAccessibleName(BacktestTab::tr("Calendar year"));
    yearSelector->setMinimumWidth(yearSelectorMinimumWidth);
    yearSelector->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    const auto minimumYear = dateEdit->minimumDate().year();
    const auto maximumYear = dateEdit->maximumDate().year();
    for (auto year = minimumYear; year <= maximumYear; ++year) {
      yearSelector->addItem(QString::number(year), year);
    }

    auto *selector = yearSelector.get();
    const auto yearButtonIndex = navigationLayout->indexOf(yearButton);
    navigationLayout->insertWidget(yearButtonIndex, yearSelector.release());
    yearButton->hide();

    QObject::connect(selector, &QComboBox::currentIndexChanged, calendar,
                     [calendar, selector](const int index) {
                       if (index >= 0) {
                         calendar->setCurrentPage(
                             selector->itemData(index).toInt(),
                             calendar->monthShown());
                       }
                     });
    QObject::connect(calendar, &QCalendarWidget::currentPageChanged, selector,
                     [selector, minimumYear](const int year, const int) {
                       const QSignalBlocker blocker{selector};
                       selector->setCurrentIndex(year - minimumYear);
                     });

    const QSignalBlocker blocker{selector};
    selector->setCurrentIndex(calendar->yearShown() - minimumYear);
  }
}

QString formatMoney(const double value) {
  return QLocale{QLocale::English, QLocale::UnitedStates}.toCurrencyString(
      value, "$", 2);
}

// Format only the cells requested by the view, even for long trading histories.
class BacktestFillModel final : public QAbstractTableModel {
public:
  explicit BacktestFillModel(QObject *parent) : QAbstractTableModel{parent} {}

  void replaceFills(std::vector<bindings::BacktestFillSnapshot> fills) {
    beginResetModel();
    fills_ = std::move(fills);
    endResetModel();
  }

  [[nodiscard]] int rowCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : static_cast<int>(fills_.size());
  }

  [[nodiscard]] int columnCount(const QModelIndex &parent = {}) const override {
    return parent.isValid() ? 0 : 5;
  }

  [[nodiscard]] QVariant headerData(int section, Qt::Orientation orientation,
                                    int role) const override {
    if (orientation != Qt::Horizontal || role != Qt::DisplayRole ||
        section < 0 || section >= columnCount()) {
      return {};
    }
    const std::array headers{BacktestTab::tr("Time"), BacktestTab::tr("Side"),
                             BacktestTab::tr("Price"),
                             BacktestTab::tr("Shares"),
                             BacktestTab::tr("Amount")};
    return headers.at(static_cast<std::size_t>(section));
  }

  [[nodiscard]] QVariant data(const QModelIndex &index,
                              int role) const override {
    if (role != Qt::DisplayRole || !index.isValid() || index.model() != this ||
        index.row() >= rowCount() || index.column() >= columnCount()) {
      return {};
    }
    const auto &fill = fills_.at(static_cast<std::size_t>(index.row()));
    switch (index.column()) {
    case 0:
      return QDateTime::fromMSecsSinceEpoch(
                 std::chrono::duration_cast<std::chrono::milliseconds>(
                     fill.timestamp.time_since_epoch())
                     .count(),
                 QTimeZone::UTC)
          .toString(Qt::ISODate);
    case 1:
      return fill.side == bindings::BacktestFillSide::buy
                 ? BacktestTab::tr("Buy")
                 : BacktestTab::tr("Sell");
    case 2:
      return QString{"$%1"}.arg(fill.price, 0, 'f', 4);
    case 3:
      return QString::number(fill.quantityShares);
    default:
      return formatMoney(fill.amount);
    }
  }

private:
  std::vector<bindings::BacktestFillSnapshot> fills_;
};

enum class RunStrategy : std::uint8_t { starter, selectable, python };

QString statusText(const bindings::BacktestOutcome outcome,
                   const RunStrategy mode) {
  if (mode == RunStrategy::python) {
    switch (outcome) {
    case bindings::BacktestOutcome::filled:
      return BacktestTab::tr("Completed — Python script");
    case bindings::BacktestOutcome::rejectedInsufficientCash:
      return BacktestTab::tr(
          "Completed — Python order rejected: insufficient cash");
    case bindings::BacktestOutcome::cancelledNoFutureMarketData:
      return BacktestTab::tr(
          "Completed — Python order cancelled: no future market data");
    default:
      return BacktestTab::tr("Completed — Python script submitted no orders");
    }
  }
  const auto strategyName = mode == RunStrategy::selectable
                                ? BacktestTab::tr("selectable strategy")
                                : BacktestTab::tr("starter order");
  if (outcome == bindings::BacktestOutcome::filled) {
    return BacktestTab::tr("Completed — %1 filled").arg(strategyName);
  }
  if (outcome == bindings::BacktestOutcome::rejectedInsufficientCash) {
    return BacktestTab::tr("Completed — %1 rejected: insufficient cash")
        .arg(strategyName);
  }
  if (outcome == bindings::BacktestOutcome::cancelledNoFutureMarketData) {
    return BacktestTab::tr("Completed — %1 cancelled: no future market data")
        .arg(strategyName);
  }
  return BacktestTab::tr("Completed — no selectable condition matched");
}

enum class ConditionMetric : std::uint8_t {
  closeChangePercent,
  previousDataDayCloseChangePercent,
  dataDayGainPercent,
  periodHighDrawdownPercent,
  periodLowReboundPercent,
  breakPeriodHigh,
  breakPeriodLow,
  close,
  sma,
  ema,
  wma,
  rsi,
  macdHistogram,
  bollingerUpper,
  atr,
  adx,
  stochasticPercentK,
  donchianUpper,
  vwap,
  obv,
  roc,
  momentum,
  trueRange,
  volume,
};

enum class MetricPeriodMeaning : std::uint8_t {
  identityOnly,
  previousDataDayMetadata,
  indicatorBars,
  macdSlowBars,
  utcDataDays,
};

enum class MetricComparisonSet : std::uint8_t {
  standard,
  previousDataDayDirection,
  upAtLeast,
  downAtLeast,
  breakPeriodHigh,
  breakPeriodLow,
};

enum class MetricDomainSource : std::uint8_t {
  indicatorOutput,
  barFieldOutput,
  fixed,
};

struct MetricDefinition final {
  ConditionMetric metric = ConditionMetric::close;
  const char *label = "";
  const char *suffix = "";
  const char *meaning = "";
  const char *example = "";
  strategy::ConditionSource source = strategy::ConditionSource::indicator;
  indicators::IndicatorKind indicator = indicators::IndicatorKind::sma;
  indicators::IndicatorOutput output = indicators::IndicatorOutput::value;
  indicators::BarField barField = indicators::BarField::close;
  MetricDomainSource domainSource = MetricDomainSource::indicatorOutput;
  indicators::NumericDomain domain = indicators::NumericDomain::price;
  MetricPeriodMeaning periodMeaning = MetricPeriodMeaning::indicatorBars;
  MetricComparisonSet comparisonSet = MetricComparisonSet::standard;
  int defaultPeriodOnSelection = 0;
  bool usesPeriod = true;
  bool positiveMagnitude = false;
  bool fixedThreshold = false;
  bool fixedComparison = false;
  bool comparisonSelectsDirection = false;
  strategy::Comparison requiredComparison = strategy::Comparison::greaterThan;
};

MetricDefinition indicatorMetric(const ConditionMetric metric,
                                 const char *label,
                                 const indicators::IndicatorKind indicator,
                                 const indicators::IndicatorOutput output,
                                 const char *suffix, const char *meaning,
                                 const char *example, const bool usesPeriod) {
  auto periodMeaning = MetricPeriodMeaning::identityOnly;
  if (metric == ConditionMetric::macdHistogram) {
    periodMeaning = MetricPeriodMeaning::macdSlowBars;
  } else if (usesPeriod) {
    periodMeaning = MetricPeriodMeaning::indicatorBars;
  }
  return {.metric = metric,
          .label = label,
          .suffix = suffix,
          .meaning = meaning,
          .example = example,
          .source = strategy::ConditionSource::indicator,
          .indicator = indicator,
          .output = output,
          .domainSource = MetricDomainSource::indicatorOutput,
          .periodMeaning = periodMeaning,
          .usesPeriod = usesPeriod};
}

MetricDefinition barFieldMetric(const ConditionMetric metric, const char *label,
                                const indicators::BarField field,
                                const char *suffix, const char *meaning,
                                const char *example) {
  return {.metric = metric,
          .label = label,
          .suffix = suffix,
          .meaning = meaning,
          .example = example,
          .source = strategy::ConditionSource::barField,
          .barField = field,
          .domainSource = MetricDomainSource::barFieldOutput,
          .periodMeaning = MetricPeriodMeaning::identityOnly,
          .usesPeriod = false};
}

MetricDefinition historicalMetric(const ConditionMetric metric,
                                  const char *label,
                                  const strategy::ConditionSource source,
                                  const char *suffix, const char *meaning,
                                  const char *example,
                                  const MetricComparisonSet comparisonSet,
                                  const bool fixedComparison,
                                  const strategy::Comparison requiredComparison,
                                  const bool fixedThreshold = false) {
  return {.metric = metric,
          .label = label,
          .suffix = suffix,
          .meaning = meaning,
          .example = example,
          .source = source,
          .domainSource = MetricDomainSource::fixed,
          .domain = fixedThreshold ? indicators::NumericDomain::scalar
                                   : indicators::NumericDomain::percent,
          .periodMeaning = MetricPeriodMeaning::utcDataDays,
          .comparisonSet = comparisonSet,
          .defaultPeriodOnSelection =
              metric == ConditionMetric::dataDayGainPercent ? 30 : 21,
          .usesPeriod = true,
          .positiveMagnitude = !fixedThreshold,
          .fixedThreshold = fixedThreshold,
          .fixedComparison = fixedComparison,
          .requiredComparison = requiredComparison};
}

MetricDefinition previousDataDayMetric() {
  return {
      .metric = ConditionMetric::previousDataDayCloseChangePercent,
      .label = "Previous data-day close change %",
      .suffix = " %",
      .meaning = "Change from the previous CSV/UTC data day close, the last "
                 "source close including extended-hours rows. The current UTC "
                 "date is excluded. Down and Up thresholds are inclusive. "
                 "Missing history does not match.",
      .example = "Enter a positive percent magnitude, such as 5 for "
                 "Down 5% or Up 5%.",
      .source = strategy::ConditionSource::previousDataDayCloseChangePercent,
      .domainSource = MetricDomainSource::fixed,
      .domain = indicators::NumericDomain::percent,
      .periodMeaning = MetricPeriodMeaning::previousDataDayMetadata,
      .comparisonSet = MetricComparisonSet::previousDataDayDirection,
      .usesPeriod = false,
      .positiveMagnitude = true,
      .comparisonSelectsDirection = true};
}

const std::array<MetricDefinition, 24> &metricDefinitions() {
  static const std::array<MetricDefinition, 24> definitions{
      MetricDefinition{.metric = ConditionMetric::closeChangePercent,
                       .label = "Close change %",
                       .suffix = " %",
                       .meaning = "Signed change from the previous actual bar "
                                  "close in percent points.",
                       .example = "5 means a 5% rise; -5 means a 5% fall.",
                       .source = strategy::ConditionSource::closeChangePercent,
                       .domainSource = MetricDomainSource::fixed,
                       .domain = indicators::NumericDomain::percent,
                       .periodMeaning = MetricPeriodMeaning::identityOnly,
                       .usesPeriod = false},
      previousDataDayMetric(),
      historicalMetric(
          ConditionMetric::dataDayGainPercent, "Up X% over selected period",
          strategy::ConditionSource::dataDayGainPercent, " %",
          "Compares the current close with the close exactly N "
          "available prior CSV/UTC data days earlier. Each data "
          "day uses its last source close including "
          "extended-hours rows. The current UTC date is "
          "excluded; missing history does not match.",
          "Enter a positive percent magnitude.", MetricComparisonSet::upAtLeast,
          true, strategy::Comparison::greaterThanOrEqual),
      historicalMetric(ConditionMetric::periodHighDrawdownPercent,
                       "Down X% from period high",
                       strategy::ConditionSource::periodHighDrawdownPercent,
                       " %",
                       "Compares the current close with the highest source "
                       "high in the prior N complete CSV/UTC data days, "
                       "including extended-hours rows. The current UTC date "
                       "is excluded; missing history does not match.",
                       "Enter a positive drawdown magnitude.",
                       MetricComparisonSet::downAtLeast, true,
                       strategy::Comparison::greaterThanOrEqual),
      historicalMetric(
          ConditionMetric::periodLowReboundPercent, "Up X% from period low",
          strategy::ConditionSource::periodLowReboundPercent, " %",
          "Compares the current close with the lowest source "
          "low in the prior N complete CSV/UTC data days, "
          "including extended-hours rows. The current UTC date "
          "is excluded; missing history does not match.",
          "Enter a positive rebound magnitude.", MetricComparisonSet::upAtLeast,
          true, strategy::Comparison::greaterThanOrEqual),
      historicalMetric(ConditionMetric::breakPeriodHigh, "Break period high",
                       strategy::ConditionSource::breakPeriodHigh, "",
                       "Every bar matches only when its close is strictly "
                       "above the highest source high in the prior N "
                       "complete CSV/UTC data days, including extended-hours "
                       "rows. The current UTC date is excluded; missing "
                       "history does not match.",
                       "Equality with the prior high does not match.",
                       MetricComparisonSet::breakPeriodHigh, true,
                       strategy::Comparison::greaterThan, true),
      historicalMetric(ConditionMetric::breakPeriodLow, "Break period low",
                       strategy::ConditionSource::breakPeriodLow, "",
                       "Every bar matches only when its close is strictly "
                       "below the lowest source low in the prior N complete "
                       "CSV/UTC data days, including extended-hours rows. "
                       "The current UTC date is excluded; missing history "
                       "does not match.",
                       "Equality with the prior low does not match.",
                       MetricComparisonSet::breakPeriodLow, true,
                       strategy::Comparison::greaterThan, true),
      barFieldMetric(
          ConditionMetric::close, "Close", indicators::BarField::close, " USD",
          "Current close price in USD.", "100 means $100 per share."),
      indicatorMetric(
          ConditionMetric::sma, "SMA", indicators::IndicatorKind::sma,
          indicators::IndicatorOutput::value, " USD", "Indicator price in USD.",
          "100 means $100 per share.", true),
      indicatorMetric(
          ConditionMetric::ema, "EMA", indicators::IndicatorKind::ema,
          indicators::IndicatorOutput::value, " USD", "Indicator price in USD.",
          "100 means $100 per share.", true),
      indicatorMetric(
          ConditionMetric::wma, "WMA", indicators::IndicatorKind::wma,
          indicators::IndicatorOutput::value, " USD", "Indicator price in USD.",
          "100 means $100 per share.", true),
      indicatorMetric(
          ConditionMetric::rsi, "RSI", indicators::IndicatorKind::rsi,
          indicators::IndicatorOutput::value, " level",
          "Dimensionless oscillator level from 0 to 100, not a "
          "price change.",
          "30 means oscillator level 30, not a 30% price drop.", true),
      indicatorMetric(ConditionMetric::macdHistogram, "MACD histogram",
                      indicators::IndicatorKind::macd,
                      indicators::IndicatorOutput::histogram, " USD",
                      "Signed price difference in USD, not a percentage.",
                      "-2 means a $2 negative difference.", true),
      indicatorMetric(ConditionMetric::bollingerUpper, "Bollinger upper",
                      indicators::IndicatorKind::bollingerBands,
                      indicators::IndicatorOutput::upper, " USD",
                      "Indicator price in USD.", "100 means $100 per share.",
                      true),
      indicatorMetric(ConditionMetric::atr, "ATR",
                      indicators::IndicatorKind::atr,
                      indicators::IndicatorOutput::value, " USD",
                      "Average price range in USD, not a percentage.",
                      "2 means a $2 range.", true),
      indicatorMetric(
          ConditionMetric::adx, "ADX", indicators::IndicatorKind::adx,
          indicators::IndicatorOutput::value, " level",
          "Dimensionless oscillator level from 0 to 100, not a "
          "price change.",
          "30 means oscillator level 30, not a 30% price drop.", true),
      indicatorMetric(ConditionMetric::stochasticPercentK, "Stochastic %K",
                      indicators::IndicatorKind::stochastic,
                      indicators::IndicatorOutput::percentK, " level",
                      "Dimensionless oscillator level from 0 to 100, not a "
                      "price change.",
                      "30 means oscillator level 30, not a 30% price drop.",
                      true),
      indicatorMetric(ConditionMetric::donchianUpper, "Donchian upper",
                      indicators::IndicatorKind::donchian,
                      indicators::IndicatorOutput::upper, " USD",
                      "Indicator price in USD.", "100 means $100 per share.",
                      true),
      indicatorMetric(
          ConditionMetric::vwap, "VWAP", indicators::IndicatorKind::vwap,
          indicators::IndicatorOutput::value, " USD", "Indicator price in USD.",
          "100 means $100 per share.", true),
      indicatorMetric(ConditionMetric::obv, "OBV",
                      indicators::IndicatorKind::obv,
                      indicators::IndicatorOutput::value, " shares",
                      "Signed cumulative on-balance volume in shares, not "
                      "dollars.",
                      "-100 means net negative 100 shares.", false),
      indicatorMetric(ConditionMetric::roc, "ROC",
                      indicators::IndicatorKind::roc,
                      indicators::IndicatorOutput::value, " %",
                      "Signed rate of change over the selected bar lookback "
                      "in percent points.",
                      "5 means a 5% rise, not 0.05%.", true),
      indicatorMetric(ConditionMetric::momentum, "Momentum",
                      indicators::IndicatorKind::momentum,
                      indicators::IndicatorOutput::value, " USD",
                      "Signed price difference in USD, not a percentage.",
                      "-2 means a $2 negative difference.", true),
      indicatorMetric(ConditionMetric::trueRange, "True range",
                      indicators::IndicatorKind::trueRange,
                      indicators::IndicatorOutput::value, " USD",
                      "Current bar true range in USD, not a percentage.",
                      "2 means a $2 range.", false),
      barFieldMetric(ConditionMetric::volume, "Volume",
                     indicators::BarField::volume, " shares",
                     "Current bar trading volume in shares.",
                     "100 means 100 shares.")};
  return definitions;
}

const MetricDefinition &metricDefinition(const ConditionMetric metric) {
  return metricDefinitions().at(static_cast<std::size_t>(metric));
}

void addConditionMetricItems(QComboBox *combo) {
  for (const auto &definition : metricDefinitions()) {
    combo->addItem(BacktestTab::tr(definition.label),
                   static_cast<int>(definition.metric));
  }
}

struct ComparisonOption final {
  const char *label;
  strategy::Comparison comparison;
};

std::span<const ComparisonOption>
comparisonOptions(const MetricComparisonSet comparisonSet) {
  static constexpr std::array standard{
      ComparisonOption{"is greater than", strategy::Comparison::greaterThan},
      ComparisonOption{"is at least", strategy::Comparison::greaterThanOrEqual},
      ComparisonOption{"is less than", strategy::Comparison::lessThan},
      ComparisonOption{"is at most", strategy::Comparison::lessThanOrEqual},
      ComparisonOption{"equals", strategy::Comparison::equal},
      ComparisonOption{"does not equal", strategy::Comparison::notEqual}};
  static constexpr std::array previousDataDay{
      ComparisonOption{"Down at least", strategy::Comparison::lessThanOrEqual},
      ComparisonOption{"Up at least",
                       strategy::Comparison::greaterThanOrEqual}};
  static constexpr std::array upAtLeast{ComparisonOption{
      "Up at least", strategy::Comparison::greaterThanOrEqual}};
  static constexpr std::array downAtLeast{ComparisonOption{
      "Down at least", strategy::Comparison::greaterThanOrEqual}};
  static constexpr std::array breakPeriodHigh{
      ComparisonOption{"Strictly above", strategy::Comparison::greaterThan}};
  static constexpr std::array breakPeriodLow{
      ComparisonOption{"Strictly below", strategy::Comparison::greaterThan}};

  switch (comparisonSet) {
  case MetricComparisonSet::standard:
    return standard;
  case MetricComparisonSet::previousDataDayDirection:
    return previousDataDay;
  case MetricComparisonSet::upAtLeast:
    return upAtLeast;
  case MetricComparisonSet::downAtLeast:
    return downAtLeast;
  case MetricComparisonSet::breakPeriodHigh:
    return breakPeriodHigh;
  case MetricComparisonSet::breakPeriodLow:
    return breakPeriodLow;
  }
  return standard;
}

void addComparisonItems(QComboBox *combo) {
  for (const auto &option : comparisonOptions(MetricComparisonSet::standard)) {
    combo->addItem(BacktestTab::tr(option.label),
                   static_cast<int>(option.comparison));
  }
}

void updateComparisonItems(const ConditionMetric metric,
                           QComboBox *comparison) {
  const auto selectedComparison =
      static_cast<strategy::Comparison>(comparison->currentData().toInt());
  comparison->clear();
  const auto &definition = metricDefinition(metric);
  for (const auto &option : comparisonOptions(definition.comparisonSet)) {
    comparison->addItem(BacktestTab::tr(option.label),
                        static_cast<int>(option.comparison));
  }
  const auto selectedIndex =
      comparison->findData(static_cast<int>(selectedComparison));
  comparison->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
}

strategy::Condition makeCondition(const ConditionMetric metric,
                                  const strategy::Comparison comparison,
                                  const double threshold, const int period) {
  const auto &definition = metricDefinition(metric);
  auto condition = strategy::Condition{
      .source = definition.source,
      .comparison = comparison,
      .threshold = threshold,
      .indicator =
          {
              .period = period,
          },
  };
  if (definition.source == strategy::ConditionSource::indicator) {
    condition.indicator = {
        .kind = definition.indicator,
        .period = period,
        .output = definition.output,
    };
  } else if (definition.source == strategy::ConditionSource::barField) {
    condition.barField = definition.barField;
  }

  if (definition.periodMeaning == MetricPeriodMeaning::macdSlowBars) {
    const auto slowPeriod = std::max(period, 2);
    condition.indicator = {
        .kind = definition.indicator,
        .period = std::max(1, slowPeriod / 2),
        .secondaryPeriod = slowPeriod,
        .signalPeriod = std::max(1, slowPeriod / 3),
        .output = definition.output,
    };
  } else if (definition.periodMeaning == MetricPeriodMeaning::utcDataDays) {
    condition.lookbackPeriod = period;
    condition.indicator = {};
  }
  if (definition.fixedComparison) {
    condition.comparison = definition.requiredComparison;
  }
  if (definition.fixedThreshold) {
    condition.threshold = 0.0;
  } else if (definition.comparisonSelectsDirection) {
    condition.threshold = comparison == strategy::Comparison::lessThanOrEqual
                              ? -threshold
                              : threshold;
  }

  switch (definition.domainSource) {
  case MetricDomainSource::fixed:
    condition.thresholdDomain = definition.domain;
    break;
  case MetricDomainSource::indicatorOutput:
    condition.thresholdDomain =
        indicators::indicatorOutputDomain(condition.indicator);
    break;
  case MetricDomainSource::barFieldOutput:
    condition.thresholdDomain = indicators::indicatorOutputDomain({
        .kind = indicators::IndicatorKind::barField,
        .field = condition.barField,
    });
    break;
  }
  return condition;
}

strategy::ConditionLogic logicFrom(const QComboBox *combo) {
  return combo->currentIndex() == 0 ? strategy::ConditionLogic::all
                                    : strategy::ConditionLogic::any;
}

strategy::Comparison comparisonFrom(const QComboBox *combo) {
  return static_cast<strategy::Comparison>(combo->currentData().toInt());
}

ConditionMetric metricFrom(const QComboBox *combo) {
  return static_cast<ConditionMetric>(combo->currentData().toInt());
}

bool isHistoricalDataDayMetric(const ConditionMetric metric) {
  return metricDefinition(metric).periodMeaning ==
         MetricPeriodMeaning::utcDataDays;
}

bool isBreakoutMetric(const ConditionMetric metric) {
  return metricDefinition(metric).fixedThreshold;
}

struct MetricDisplay {
  QString suffix;
  QString meaning;
  QString example;
  bool usesPeriod{false};
};

MetricDisplay displayFor(const ConditionMetric metric) {
  const auto &definition = metricDefinition(metric);
  return {QString::fromLatin1(definition.suffix),
          BacktestTab::tr(definition.meaning),
          BacktestTab::tr(definition.example), definition.usesPeriod};
}

void updateMetricDisplay(QComboBox *metric, QDoubleSpinBox *threshold,
                         QSpinBox *period, QComboBox *comparison) {
  const auto selectedMetric = metricFrom(metric);
  const auto selectedMetricValue = static_cast<int>(selectedMetric);
  const auto previousMetricValue =
      metric->property("lastConditionMetric").toInt();
  const auto &definition = metricDefinition(selectedMetric);
  if (previousMetricValue != selectedMetricValue) {
    if (definition.defaultPeriodOnSelection > 0) {
      period->setValue(definition.defaultPeriodOnSelection);
    }
    metric->setProperty("lastConditionMetric", selectedMetricValue);
  }
  updateComparisonItems(selectedMetric, comparison);
  const auto display = displayFor(metricFrom(metric));
  const auto name = metric->currentText();
  const auto explanation =
      QString{"%1: %2 %3"}.arg(name, display.meaning, display.example);
  metric->setToolTip(explanation);
  metric->setAccessibleDescription(explanation);
  threshold->setSuffix(display.suffix);
  const bool positiveMagnitude = definition.positiveMagnitude;
  if (isBreakoutMetric(selectedMetric)) {
    threshold->setRange(0.0, 0.0);
    threshold->setValue(0.0);
  } else {
    threshold->setRange(positiveMagnitude ? 0.0001 : -1'000'000'000.0,
                        1'000'000'000.0);
  }
  comparison->setEnabled(metric->isEnabled() && !definition.fixedComparison);
  threshold->setEnabled(metric->isEnabled() &&
                        !isBreakoutMetric(selectedMetric));
  threshold->setToolTip(explanation);
  threshold->setAccessibleDescription(explanation);
  auto periodHelp = QString{};
  if (isHistoricalDataDayMetric(selectedMetric)) {
    period->setSuffix(BacktestTab::tr(" UTC data days"));
    period->setAccessibleName(BacktestTab::tr("Lookback in UTC data days"));
    periodHelp = BacktestTab::tr(
        "Uses the prior N available CSV/UTC dates with source rows. Empty "
        "dates are skipped, all N dates are required, and extended-hours "
        "rows are included. The current UTC date is excluded.");
  } else if (definition.periodMeaning ==
             MetricPeriodMeaning::previousDataDayMetadata) {
    period->setSuffix({});
    period->setAccessibleName(BacktestTab::tr("Strategy period metadata"));
    periodHelp = BacktestTab::tr(
        "This metric uses UTC data days, not bars. The editable value remains "
        "part of the strategy identity for compatibility.");
  } else if (!display.usesPeriod) {
    period->setSuffix({});
    period->setAccessibleName(BacktestTab::tr("Indicator period"));
    periodHelp = BacktestTab::tr(
        "This metric does not use a period in its formula. The editable value "
        "remains part of the strategy identity for compatibility.");
  } else if (definition.periodMeaning == MetricPeriodMeaning::macdSlowBars) {
    period->setSuffix({});
    period->setAccessibleName(BacktestTab::tr("Indicator period"));
    periodHelp = BacktestTab::tr(
        "MACD slow period in bars; insufficient warm-up bars produce no "
        "signal.");
  } else {
    period->setSuffix({});
    period->setAccessibleName(BacktestTab::tr("Indicator period"));
    periodHelp = BacktestTab::tr(
        "Indicator lookback in bars, not calendar days or months; insufficient "
        "warm-up bars produce no signal.");
  }
  period->setToolTip(periodHelp);
  period->setAccessibleDescription(period->toolTip());
}

struct ConditionRowControls final {
  QComboBox *logic{};
  QComboBox *metric{};
  QComboBox *comparison{};
  QDoubleSpinBox *threshold{};
  QSpinBox *period{};
  QCheckBox *secondEnabled{};
  QComboBox *secondMetric{};
  QComboBox *secondComparison{};
  QDoubleSpinBox *secondThreshold{};
  QSpinBox *secondPeriod{};
};

struct SelectableConditionControls final {
  ConditionRowControls buy;
  ConditionRowControls sell;
};

strategy::ConditionGroup
makeConditionGroup(const ConditionRowControls &controls) {
  auto group = strategy::ConditionGroup{
      .logic = logicFrom(controls.logic),
      .conditions = {makeCondition(
          metricFrom(controls.metric), comparisonFrom(controls.comparison),
          controls.threshold->value(), controls.period->value())},
  };
  if (controls.secondEnabled->isChecked()) {
    group.conditions.push_back(makeCondition(
        metricFrom(controls.secondMetric),
        comparisonFrom(controls.secondComparison),
        controls.secondThreshold->value(), controls.secondPeriod->value()));
  }
  return group;
}

} // namespace

struct BacktestTab::RunState final {
  using BacktestResult = core::Result<bindings::BacktestSnapshot>;
  using VerificationResult = core::Result<results::VerificationEvidence>;
  using PublishResult = core::Result<std::string>;
  using DraftListResult = core::Result<bindings::ResultCatalogSnapshot>;
  using DiscardResult = core::Result<void>;

  ~RunState() {
    cancellation.requestCancellation();
    draftCancellation.requestCancellation();
    watcher.waitForFinished();
    verificationWatcher.waitForFinished();
    publishWatcher.waitForFinished();
    draftListWatcher.waitForFinished();
    discardWatcher.waitForFinished();
    if (executionSlot != nullptr) {
      executionSlot->release(slotOwner);
    }
  }

  RunState() = default;
  RunState(const RunState &) = delete;
  RunState &operator=(const RunState &) = delete;
  RunState(RunState &&) = delete;
  RunState &operator=(RunState &&) = delete;

  core::CancellationSource cancellation;
  // Draft I/O survives run/verification cancellation and stops on destruction.
  core::CancellationSource draftCancellation;
  QFutureWatcher<BacktestResult> watcher;
  QFutureWatcher<VerificationResult> verificationWatcher;
  QFutureWatcher<PublishResult> publishWatcher;
  QFutureWatcher<DraftListResult> draftListWatcher;
  QFutureWatcher<DiscardResult> discardWatcher;
  RunStrategy strategyMode = RunStrategy::starter;
  bool openAfterPublish = false;
  bool runFromStrategy = false;
  bool strategyRunStarted = false;
  QString pythonSourceUtf8;
  QString pythonParametersJson;
  BacktestTab::VerificationRunner verificationRunner;
  BacktestTab::ConsentProvider consentProvider;
  std::shared_ptr<ExecutionSlot> executionSlot;
  const void *slotOwner = nullptr;
  bool dataSourceReady = true;
  std::optional<bindings::PersistedBacktestStorage> applicationStorage;
  std::string snapshotId;
  std::size_t snapshotGeneration = 0;
  SelectableConditionControls conditionControls;
  BacktestFillModel *fillModel = nullptr;
};

namespace {

using BacktestResult = core::Result<bindings::BacktestSnapshot>;
using VerificationResult = core::Result<results::VerificationEvidence>;
using DraftListResult = core::Result<bindings::ResultCatalogSnapshot>;
using PublishResult = core::Result<std::string>;
using DiscardResult = core::Result<void>;

VerificationResult runPersistedVerification(
    const bindings::PersistedBacktestStorage &storage,
    const bindings::PythonWorkerPaths &workerPaths,
    const bindings::BacktestConfiguration &configuration,
    const core::CancellationToken &cancellation,
    const bindings::PythonVerificationProgressObserver &observe) {
  auto selectedStorage = storage;
  if (!configuration.snapshotId.empty()) {
    selectedStorage.snapshotId = configuration.snapshotId;
  }
  return bindings::verifyPersistedPythonBacktestConfiguration(
      configuration, selectedStorage, workerPaths.resourcesRoot,
      workerPaths.workerBootstrapPath, observe, cancellation);
}

struct WorkerFailureMessage final {
  const char *prefix;
  const char *detail;
};

template <typename T>
core::Result<T> workerFailure(const WorkerFailureMessage message) noexcept {
  try {
    auto text = std::string{message.prefix};
    if (message.detail != nullptr) {
      text.append(message.detail);
    }
    return core::Result<T>{
        core::makeError(core::ErrorCode::internal, std::move(text))};
  } catch (...) {
    auto error = core::Error{};
    error.code = core::ErrorCode::internal;
    return core::Result<T>{std::move(error)};
  } // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.
}

template <typename T>
core::Result<T> workerFailure(const char *message) noexcept {
  return workerFailure<T>(WorkerFailureMessage{message, nullptr});
}

BacktestResult
runConfigured(const bindings::PersistedBacktestStorage &storage,
              const bindings::BacktestConfiguration &configuration,
              const core::CancellationToken &cancellation) {
  auto selectedStorage = storage;
  if (!configuration.snapshotId.empty()) {
    selectedStorage.snapshotId = configuration.snapshotId;
  }
  return bindings::runPersistedBacktestConfiguration(
      configuration, selectedStorage, cancellation);
}

struct DraftActionWidgets final {
  BacktestTab *owner =
      nullptr; // Non-owning; Qt connections use owner as context.
  QPushButton *run = nullptr;
  QPushButton *saveResult = nullptr;
  QPushButton *saveAndReplay = nullptr;
  QLineEdit *resultName = nullptr;
  QPushButton *refreshDrafts = nullptr;
  QPushButton *discardDraft = nullptr;
  QComboBox *drafts = nullptr;
  ResultRecoveryNoticeLabel *recoveryNotices = nullptr;
  QLabel *status = nullptr;
  QFutureWatcher<BacktestResult> *runWatcher = nullptr;
  QFutureWatcher<VerificationResult> *verificationWatcher = nullptr;
  QFutureWatcher<DraftListResult> *draftListWatcher = nullptr;
  QFutureWatcher<PublishResult> *publishWatcher = nullptr;
  QFutureWatcher<DiscardResult> *discardWatcher = nullptr;
  core::CancellationSource *cancellation = nullptr;
  bool *openAfterPublish = nullptr;
};

bool draftActionsAreIdle(const DraftActionWidgets &controls) {
  return !controls.runWatcher->isRunning() &&
         !controls.verificationWatcher->isRunning() &&
         !controls.publishWatcher->isRunning() &&
         !controls.discardWatcher->isRunning();
}

void setDraftActionEmphasis(const DraftActionWidgets &controls,
                            const bool hasResult) {
  setActionEmphasis(*controls.run, hasResult ? QStringLiteral("secondary")
                                             : QStringLiteral("primary"));
  setActionEmphasis(*controls.saveResult, QStringLiteral("secondary"));
  setActionEmphasis(*controls.saveAndReplay, hasResult
                                                 ? QStringLiteral("primary")
                                                 : QStringLiteral("secondary"));
}

void updateDraftActionAvailability(const DraftActionWidgets &controls) {
  const auto idle = draftActionsAreIdle(controls);
  const auto hasResult =
      !controls.saveResult->property("resultId").toString().isEmpty();
  controls.saveResult->setEnabled(hasResult && idle);
  controls.saveAndReplay->setEnabled(hasResult && idle);
  controls.discardDraft->setEnabled(controls.drafts->currentIndex() >= 0 &&
                                    idle);
  if (idle) {
    setDraftActionEmphasis(controls, hasResult);
  }
}

QString verificationStatusText(const results::VerificationEvidence &evidence) {
  const auto attempts = static_cast<qulonglong>(evidence.attempts.size());
  switch (evidence.status) {
  case results::VerificationStatus::running:
    return QObject::tr("Reproducibility verification: attempt %1 of 3…")
        .arg(attempts + (evidence.progressOrdinal > attempts ? 1U : 0U));
  case results::VerificationStatus::verified:
    return QObject::tr("Reproducibility verified across 3 fresh runs");
  case results::VerificationStatus::mismatch:
    return QObject::tr("Reproducibility mismatch after %1 attempts")
        .arg(attempts);
  case results::VerificationStatus::failed:
    return QObject::tr("Reproducibility verification failed after %1 attempts")
        .arg(attempts);
  case results::VerificationStatus::canceled:
    return QObject::tr(
               "Reproducibility verification canceled after %1 attempts")
        .arg(attempts);
  case results::VerificationStatus::interrupted:
    return QObject::tr("Reproducibility verification was interrupted");
  }
  return QObject::tr("Reproducibility verification status is unavailable");
}

QString runStatusText(const results::RunStatus status) {
  switch (status) {
  case results::RunStatus::running:
    return QObject::tr("running");
  case results::RunStatus::completed:
    return QObject::tr("completed");
  case results::RunStatus::failed:
    return QObject::tr("failed");
  case results::RunStatus::canceled:
    return QObject::tr("canceled");
  case results::RunStatus::interrupted:
    return QObject::tr("interrupted");
  case results::RunStatus::incomplete:
    return QObject::tr("incomplete");
  }
  return QObject::tr("unknown");
}

QString sourceConsentKey(const std::string &sourceHash) {
  return QString{"pythonStrategy/consent/api-1/%1"}.arg(
      QString::fromStdString(sourceHash));
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

bool requestPythonSourceConsent(const std::string &sourceHash) {
  QSettings settings;
  const auto key = sourceConsentKey(sourceHash);
  if (settings.value(key, false).toBool()) {
    return true;
  }
  QMessageBox dialog{QMessageBox::Warning,
                     QObject::tr("Allow Python Script code?"),
                     QObject::tr("Python strategies run trusted local code. "
                                 "They are not sandboxed and may access the "
                                 "same account and files as this application."),
                     QMessageBox::NoButton};
  dialog.setInformativeText(QObject::tr("API version: 1\nSource SHA-256: %1")
                                .arg(QString::fromStdString(sourceHash)));
  auto *allow = dialog.addButton(QObject::tr("Allow this source"),
                                 QMessageBox::AcceptRole);
  dialog.addButton(QMessageBox::Cancel);
  dialog.exec();
  if (dialog.clickedButton() != allow) {
    return false;
  }
  settings.setValue(key, true);
  settings.sync();
  return settings.status() == QSettings::NoError;
}

bool ensurePythonConsent(const bindings::PythonStrategyConfiguration &config,
                         const BacktestTab::ConsentProvider &provider) {
  const auto sourceHash = core::sha256(config.sourceUtf8);
  return provider ? provider(sourceHash)
                  : requestPythonSourceConsent(sourceHash);
}

std::function<void()>
connectDraftListing(const DraftActionWidgets &controls,
                    BacktestTab::DraftLister draftLister) {
  QObject::connect(
      controls.draftListWatcher, &QFutureWatcher<DraftListResult>::finished,
      controls.owner, [controls] {
        controls.refreshDrafts->setEnabled(true);
        const auto previous = controls.drafts->currentData().toString();
        const auto listed = controls.draftListWatcher->result();
        if (!listed.ok()) {
          setLabelText(
              controls.status,
              QObject::tr("Cannot load unsaved runs — %1")
                  .arg(QString::fromStdString(listed.error().message)));
          if (draftActionsAreIdle(controls)) {
            const auto hasResult =
                !controls.saveResult->property("resultId").toString().isEmpty();
            setDraftActionEmphasis(controls, hasResult);
          }
          return;
        }
        controls.recoveryNotices->present(listed.value().notices);
        {
          const QSignalBlocker blockSelection{controls.drafts};
          controls.drafts->clear();
          for (const auto &entry : listed.value().entries) {
            const auto draftId = QString::fromStdString(entry.resultId);
            controls.drafts->addItem(draftId, draftId);
          }
          const auto previousIndex = controls.drafts->findData(previous);
          if (previousIndex >= 0) {
            controls.drafts->setCurrentIndex(previousIndex);
            if (controls.saveResult->property("resultId")
                    .toString()
                    .isEmpty()) {
              controls.saveResult->setProperty("resultId",
                                               controls.drafts->currentData());
            }
          } else if (previous.isEmpty() && controls.drafts->count() > 0) {
            controls.drafts->setCurrentIndex(0);
            controls.saveResult->setProperty("resultId",
                                             controls.drafts->currentData());
          } else {
            controls.drafts->setCurrentIndex(-1);
          }
        }
        updateDraftActionAvailability(controls);
      });

  auto refresh = [controls, listDrafts = std::move(draftLister)] {
    if (controls.draftListWatcher->isRunning()) {
      return;
    }
    controls.refreshDrafts->setEnabled(false);
    const auto cancellation = controls.cancellation->token();
    controls.draftListWatcher->setFuture(
        QtConcurrent::run([listDrafts, cancellation] {
          try {
            return listDrafts(cancellation);
          } catch (const std::exception &error) {
            return DraftListResult{core::makeError(
                core::ErrorCode::internal,
                std::string{"draft list worker failed: "} + error.what())};
          } catch (...) {
            return DraftListResult{core::makeError(core::ErrorCode::internal,
                                                   "draft list worker failed")};
          }
        }));
  };
  QObject::connect(controls.refreshDrafts, &QPushButton::clicked,
                   controls.owner, refresh);
  QObject::connect(
      controls.drafts, qOverload<int>(&QComboBox::currentIndexChanged),
      controls.owner, [controls](const int) {
        const auto draftId = controls.drafts->currentData().toString();
        if (!draftId.isEmpty()) {
          controls.saveResult->setProperty("resultId", draftId);
        }
        updateDraftActionAvailability(controls);
      });
  return refresh;
}

void connectDraftDiscard(const DraftActionWidgets &controls,
                         BacktestTab::DraftDiscarder draftDiscarder,
                         const std::function<void()> &refresh) {
  QObject::connect(
      controls.discardWatcher, &QFutureWatcher<DiscardResult>::finished,
      controls.owner, [controls, refresh] {
        controls.run->setEnabled(
            controls.run->property("dataSourceReady").toBool());
        const auto discarded = controls.discardWatcher->result();
        if (!discarded.ok()) {
          setLabelText(controls.status, QObject::tr("Cannot discard draft — %1")
                                            .arg(QString::fromStdString(
                                                discarded.error().message)));
          const auto hasDraft =
              !controls.drafts->currentData().toString().isEmpty();
          const auto hasResult =
              !controls.saveResult->property("resultId").toString().isEmpty();
          controls.discardDraft->setEnabled(hasDraft);
          controls.saveResult->setEnabled(hasResult);
          controls.saveAndReplay->setEnabled(hasResult);
          return;
        }
        if (controls.saveResult->property("resultId") ==
            controls.discardDraft->property("resultId")) {
          controls.saveResult->setProperty("resultId", QString{});
          controls.saveResult->setEnabled(false);
          controls.saveAndReplay->setEnabled(false);
        }
        controls.discardDraft->setProperty("resultId", QString{});
        setLabelText(controls.status, QObject::tr("Draft discarded"));
        const auto hasResult =
            !controls.saveResult->property("resultId").toString().isEmpty();
        setDraftActionEmphasis(controls, hasResult);
        refresh();
      });
  QObject::connect(
      controls.discardDraft, &QPushButton::clicked, controls.owner,
      [controls, discardResult = std::move(draftDiscarder)] {
        const auto resultId = controls.drafts->currentData().toString();
        if (resultId.isEmpty() || controls.discardWatcher->isRunning()) {
          return;
        }
        controls.discardDraft->setEnabled(false);
        controls.discardDraft->setProperty("resultId", resultId);
        controls.run->setEnabled(false);
        controls.saveResult->setEnabled(false);
        controls.saveAndReplay->setEnabled(false);
        const auto cancellation = controls.cancellation->token();
        controls.discardWatcher->setFuture(QtConcurrent::run(
            [discardResult, draftId = resultId.toStdString(), cancellation] {
              try {
                return discardResult(draftId, cancellation);
              } catch (const std::exception &error) {
                return DiscardResult{core::makeError(
                    core::ErrorCode::internal,
                    std::string{"draft discard worker failed: "} +
                        error.what())};
              } catch (...) {
                return DiscardResult{core::makeError(
                    core::ErrorCode::internal, "draft discard worker failed")};
              }
            }));
      });
}

void connectDraftPublish(const DraftActionWidgets &controls,
                         BacktestTab::ResultPublisher publisher,
                         const std::function<void()> &refresh) {
  QObject::connect(
      controls.publishWatcher, &QFutureWatcher<PublishResult>::finished,
      controls.owner, [controls, refresh] {
        controls.run->setEnabled(
            controls.run->property("dataSourceReady").toBool());
        const auto published = controls.publishWatcher->result();
        if (!published.ok()) {
          const auto hasResult =
              !controls.saveResult->property("resultId").toString().isEmpty();
          controls.saveResult->setEnabled(hasResult);
          controls.saveAndReplay->setEnabled(hasResult);
          controls.discardDraft->setEnabled(
              !controls.drafts->currentData().toString().isEmpty());
          setLabelText(controls.status, QObject::tr("Cannot save — %1")
                                            .arg(QString::fromStdString(
                                                published.error().message)));
          *controls.openAfterPublish = false;
          return;
        }
        const auto resultId = QString::fromStdString(published.value());
        setLabelText(controls.status,
                     QObject::tr("Saved result %1").arg(resultId));
        if (*controls.openAfterPublish) {
          emit controls.owner->openResultInReplay(resultId);
        }
        *controls.openAfterPublish = false;
        refresh();
      });

  const auto beginPublish = [controls, publishResult = std::move(publisher)](
                                const bool openAfterPublish) {
    const auto resultId = controls.saveResult->property("resultId").toString();
    if (resultId.isEmpty() || controls.publishWatcher->isRunning()) {
      return;
    }
    const auto displayName = controls.resultName->text().trimmed();
    if (displayName.toUtf8().size() > 160 ||
        std::ranges::any_of(displayName, [](const QChar character) {
          return character.isNull() ||
                 character.category() == QChar::Other_Control;
        })) {
      setLabelText(controls.status,
                   QObject::tr("Cannot save — Result name is too long or "
                               "contains control characters"));
      return;
    }
    controls.run->setEnabled(false);
    controls.saveResult->setEnabled(false);
    controls.saveAndReplay->setEnabled(false);
    controls.discardDraft->setEnabled(false);
    setLabelText(controls.status, QObject::tr("Saving result…"));
    *controls.openAfterPublish = openAfterPublish;
    const auto cancellation = controls.cancellation->token();
    controls.publishWatcher->setFuture(
        QtConcurrent::run([publishResult, draftId = resultId.toStdString(),
                           name = displayName.toStdString(), cancellation] {
          try {
            return publishResult(draftId, name, cancellation);
          } catch (const std::exception &error) {
            return PublishResult{core::makeError(
                core::ErrorCode::internal,
                std::string{"save worker failed: "} + error.what())};
          } catch (...) {
            return PublishResult{core::makeError(core::ErrorCode::internal,
                                                 "save worker failed")};
          }
        }));
  };
  QObject::connect(controls.saveResult, &QPushButton::clicked, controls.owner,
                   [beginPublish] { beginPublish(false); });
  QObject::connect(controls.saveAndReplay, &QPushButton::clicked,
                   controls.owner, [beginPublish] { beginPublish(true); });
}

} // namespace

BacktestTab::BacktestTab(QWidget *parent)
    : BacktestTab(
          [](const bindings::BacktestConfiguration &configuration,
             const core::CancellationToken &cancellation) {
            return bindings::runBacktestConfiguration(configuration,
                                                      cancellation);
          },
          parent) {}

std::unique_ptr<BacktestTab>
BacktestTab::createApplicationConfigured(QWidget *parent) {
  const auto applicationRoot = std::filesystem::path{
      QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)
          .toStdU16String()};
  const auto configuredPath = [](const char *name,
                                 const std::filesystem::path &fallback) {
    const auto value = qEnvironmentVariable(name);
    return value.isEmpty() ? fallback
                           : std::filesystem::path{value.toStdU16String()};
  };
  const bindings::PersistedBacktestStorage storage{
      .resultStore =
          configuredPath("BTE_RESULT_STORE", applicationRoot / "Results"),
      .dataStore = configuredPath("BTE_DATA_STORE", applicationRoot / "Data"),
      .snapshotId = qEnvironmentVariable("BTE_DATA_SNAPSHOT_ID").toStdString(),
      .strategyHash = {},
  };
  auto tab = std::make_unique<BacktestTab>(
      std::bind_front(runConfigured, storage),
      std::bind_front(bindings::publishBacktestDraft, storage),
      std::bind_front(bindings::listBacktestDraftCatalog, storage),
      std::bind_front(bindings::discardBacktestDraft, storage), parent);
  tab->runState_->applicationStorage = storage;
  tab->runState_->snapshotId = storage.snapshotId;
  auto applicationPath = std::filesystem::path{
      QCoreApplication::applicationDirPath().toStdU16String()};
  auto resources = applicationPath / "Resources";
  if (applicationPath.filename() == "MacOS" &&
      applicationPath.parent_path().filename() == "Contents") {
    resources = applicationPath.parent_path() / "Resources";
  }
  const auto bootstrap = resources / "Python" / "worker_bootstrap.py";
  tab->setVerificationRunner(
      std::bind_front(runPersistedVerification, storage,
                      bindings::PythonWorkerPaths{
                          .resourcesRoot = resources,
                          .workerBootstrapPath = bootstrap,
                      }));

  tab->runState_->dataSourceReady = false;
  auto *run = tab->findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      tab->findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *symbol = tab->findChild<QComboBox *>("backtestSymbolCombo");
  auto *sourceStatus = tab->findChild<QLabel *>("backtestSourceStatusLabel");
  run->setProperty("dataSourceReady", false);
  run->setEnabled(false);
  verify->setEnabled(false);
  symbol->clear();
  if (storage.snapshotId.empty()) {
    setLabelText(
        sourceStatus,
        QObject::tr("No data snapshot is configured. Start the app with "
                    "Launch.sh to build and select a local snapshot."));
    return tab;
  }

  setLabelText(sourceStatus, QObject::tr("Verifying data snapshot…"));
  using SnapshotSummaryResult =
      core::Result<bindings::BacktestDataSnapshotSummary>;
  auto *sourceWatcher =
      std::make_unique<QFutureWatcher<SnapshotSummaryResult>>(tab.get())
          .release();
  QObject::connect(
      sourceWatcher, &QFutureWatcher<SnapshotSummaryResult>::finished,
      tab.get(),
      [tabPointer = tab.get(), sourceWatcher, run, verify, symbol,
       sourceStatus] {
        if (tabPointer->runState_->snapshotGeneration != 0) {
          return;
        }
        const auto result = sourceWatcher->result();
        if (!result.ok()) {
          setLabelText(
              sourceStatus,
              QObject::tr("Data snapshot is unavailable — %1. Run Launch.sh "
                          "to rebuild the local snapshot.")
                  .arg(QString::fromStdString(result.error().message)));
          return;
        }
        const auto &summary = result.value();
        if (summary.barCount == 0U || summary.symbols.empty()) {
          setLabelText(
              sourceStatus,
              QObject::tr("The selected snapshot is valid but contains no "
                          "market bars. Run Launch.sh to build a populated "
                          "snapshot."));
          return;
        }
        for (const auto &availableSymbol : summary.symbols) {
          symbol->addItem(QString::fromStdString(availableSymbol));
        }
        tabPointer->runState_->dataSourceReady = true;
        run->setProperty("dataSourceReady", true);
        run->setEnabled(true);
        verify->setEnabled(
            tabPointer->findChild<QComboBox *>("backtestStrategyCombo")
                    ->currentIndex() == 2 &&
            static_cast<bool>(tabPointer->runState_->verificationRunner));
        setLabelText(
            sourceStatus,
            QObject::tr("Verified snapshot manifest %1 — %2 symbols, %3 hourly "
                        "bars; selected data is validated at run time")
                .arg(QString::fromStdString(summary.snapshotId.substr(0, 8)))
                .arg(summary.symbols.size())
                .arg(static_cast<qulonglong>(summary.barCount)));
      });
  using SnapshotSummaryLoader = detail::SnapshotSummaryResult (*)(
      const bindings::PersistedBacktestStorage &) noexcept;
  const auto snapshotSummaryLoader = static_cast<SnapshotSummaryLoader>(
      &detail::loadSnapshotSummaryWithoutExceptions);
  sourceWatcher->setFuture(QtConcurrent::run(snapshotSummaryLoader, storage));
  return tab;
}

void BacktestTab::setDataSnapshot(const QString &snapshotId) {
  const auto configuredStorage = runState_->applicationStorage;
  if (!configuredStorage.has_value()) {
    emit dataSnapshotApplied(snapshotId, false);
    return;
  }
  auto storage = configuredStorage.value();
  storage.snapshotId = snapshotId.toStdString();
  const auto generation = ++runState_->snapshotGeneration;
  using SnapshotSummaryResult =
      core::Result<bindings::BacktestDataSnapshotSummary>;
  auto *watcher =
      std::make_unique<QFutureWatcher<SnapshotSummaryResult>>(this).release();
  QObject::connect(
      watcher, &QFutureWatcher<SnapshotSummaryResult>::finished, this,
      [this, watcher, generation, snapshotId, storage] {
        const auto result = watcher->result();
        watcher->deleteLater();
        if (generation != runState_->snapshotGeneration) {
          emit dataSnapshotApplied(snapshotId, false);
          return;
        }
        if (!result.ok() || result.value().symbols.empty() ||
            result.value().barCount == 0U) {
          emit dataSnapshotApplied(snapshotId, false);
          return;
        }
        auto *symbol = findChild<QComboBox *>("backtestSymbolCombo");
        const auto selected = symbol->currentText();
        {
          symbol->clear();
          for (const auto &item : result.value().symbols) {
            symbol->addItem(QString::fromStdString(item));
          }
          const auto index = symbol->findText(selected);
          if (index >= 0) {
            symbol->setCurrentIndex(index);
          }
        }
        runState_->snapshotId = storage.snapshotId;
        runState_->applicationStorage = storage;
        runState_->dataSourceReady = true;
        auto *run = findChild<QPushButton *>("backtestRunButton");
        run->setProperty("dataSourceReady", true);
        run->setEnabled(true);
        auto *verify =
            findChild<QPushButton *>("backtestVerifyReproducibilityButton");
        verify->setEnabled(
            findChild<QComboBox *>("backtestStrategyCombo")->currentIndex() ==
                2 &&
            static_cast<bool>(runState_->verificationRunner));
        setLabelText(
            findChild<QLabel *>("backtestSourceStatusLabel"),
            tr("Verified snapshot manifest %1 — %2 symbols, %3 hourly bars; "
               "selected data is validated at run time")
                .arg(snapshotId.left(8))
                .arg(result.value().symbols.size())
                .arg(static_cast<qulonglong>(result.value().barCount)));
        emit dataSnapshotApplied(snapshotId, true);
      });
  using SnapshotSummaryLoader = detail::SnapshotSummaryResult (*)(
      const bindings::PersistedBacktestStorage &) noexcept;
  const auto loader = static_cast<SnapshotSummaryLoader>(
      &detail::loadSnapshotSummaryWithoutExceptions);
  watcher->setFuture(QtConcurrent::run(loader, storage));
}

BacktestTab::BacktestTab(BacktestRunner runner, QWidget *parent)
    : BacktestTab(
          std::move(runner),
          [](const std::string &, const std::string &,
             const core::CancellationToken &) {
            return core::Result<std::string>{core::makeError(
                core::ErrorCode::invalidArgument,
                "Result saving requires persisted Backtest storage")};
          }, // GCOVR_EXCL_LINE: the compiler emits no executable instruction
             // here.
          parent) {}

BacktestTab::BacktestTab(BacktestRunner runner, ResultPublisher publisher,
                         QWidget *parent)
    : BacktestTab(
          std::move(runner), std::move(publisher),
          [](const core::CancellationToken &) {
            return core::Result<bindings::ResultCatalogSnapshot>{
                bindings::ResultCatalogSnapshot{}};
          }, // GCOVR_EXCL_LINE: the compiler emits no executable instruction
             // here.
          [](const std::string &, const core::CancellationToken &) {
            return core::Result<void>{core::makeError(
                core::ErrorCode::invalidArgument,
                "Draft discard requires persisted Backtest storage")};
          }, // GCOVR_EXCL_LINE: the compiler emits no executable instruction
             // here.
          parent) {}

BacktestTab::BacktestTab(BacktestRunner runner, ResultPublisher publisher,
                         DraftLister draftLister, DraftDiscarder draftDiscarder,
                         QWidget *parent)
    : QWidget(parent), runState_(std::make_unique<RunState>()) {
  setObjectName("backtestTab");
  setAccessibleName("Backtest tab");
  setStyleSheet(desktopTabStyleSheet() + QStringLiteral(R"(
    #backtestSaveResultButton:enabled,
    #backtestSaveAndReplayButton:enabled,
    #backtestDiscardDraftButton:enabled,
    #backtestRefreshUnsavedRunsButton:enabled,
    #backtestVerifyReproducibilityButton:enabled {
      background: #263747;
      border-color: #71899a;
    }
    QPushButton[actionEmphasis="primary"]:enabled {
      background: #176e78;
      border-color: #76c7ce;
      color: #ffffff;
      font-weight: 700;
    }
    QLabel[summaryEmphasis="secondary"] {
      color: #9bb2c8;
      font-size: 12px;
    }
    #backtestTradeLogEmptyStateLabel {
      background: #0d1d2c;
      border: 1px solid #71899a;
      border-radius: 6px;
      color: #9bb2c8;
      padding: 10px;
    }
    #backtestEquityLabel,
    #backtestPnlLabel {
      color: #f3f8fc;
      font-size: 16px;
      font-weight: 700;
    }
  )"));

  auto *pageLayout = std::make_unique<QVBoxLayout>(this).release();
  pageLayout->setContentsMargins(0, 0, 0, 0);
  auto *scrollArea = std::make_unique<QScrollArea>(this).release();
  scrollArea->setObjectName("backtestScrollArea");
  scrollArea->setAccessibleName(tr("Backtest page content"));
  scrollArea->setWidgetResizable(true);
  scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  auto *content = std::make_unique<QWidget>().release();
  content->setObjectName("backtestScrollContent");
  content->setAccessibleName(tr("Backtest page content"));
  content->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
  auto *root = std::make_unique<QVBoxLayout>(content).release();
  root->setContentsMargins(18, 16, 18, 16);
  root->setSpacing(12);
  pageLayout->addWidget(scrollArea);
  scrollArea->setWidget(content);

  auto *title = makeLabel(tr("Backtest"), "backtestTitleLabel", this);
  auto titleFont = title->font();
  titleFont.setPointSize(18);
  titleFont.setBold(true);
  title->setFont(titleFont);
  root->addWidget(title);
  root->addWidget(makeLabel(tr("Starter orders and Selectable Conditions both "
                               "become eligible only at the next actual bar "
                               "open."),
                            "backtestScopeLabel", this));

  auto *configuration =
      std::make_unique<QGroupBox>(tr("Run configuration"), this).release();
  configuration->setObjectName("backtestConfigurationBox");
  configuration->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
  configuration->setAccessibleName("Backtest run configuration");
  auto *form = std::make_unique<QGridLayout>(configuration).release();

  auto *symbol = std::make_unique<QComboBox>(configuration).release();
  symbol->setObjectName("backtestSymbolCombo");
  symbol->setAccessibleName("Backtest symbol");
  internal::configureSymbolPicker(*symbol);
  symbol->addItems({"AAPL", "MSFT", "NVDA"});

  auto *strategyCombo = std::make_unique<QComboBox>(configuration).release();
  strategyCombo->setObjectName("backtestStrategyCombo");
  strategyCombo->setAccessibleName("Backtest strategy");
  strategyCombo->addItem(tr("Starter market buy"));
  strategyCombo->addItem(tr("Selectable conditions"));
  strategyCombo->addItem(tr("Python Script draft"));

  auto *start =
      std::make_unique<QDateEdit>(QDate{2018, 5, 1}, configuration).release();
  start->setObjectName("backtestStartDateEdit");
  start->setAccessibleName("Backtest start date");
  start->setCalendarPopup(true);
  addYearSelector(start, "backtestStartYearCombo");

  auto *end =
      std::make_unique<QDateEdit>(QDate{2018, 5, 3}, configuration).release();
  end->setObjectName("backtestEndDateEdit");
  end->setAccessibleName("Backtest end date");
  end->setCalendarPopup(true);
  addYearSelector(end, "backtestEndYearCombo");

  auto *capital = std::make_unique<QDoubleSpinBox>(configuration).release();
  capital->setObjectName("backtestInitialCapitalSpinBox");
  capital->setAccessibleName("Backtest initial capital");
  capital->setRange(1.0, 1'000'000'000.0);
  capital->setDecimals(2);
  capital->setPrefix("$");
  capital->setValue(100'000.0);

  auto *quantity = std::make_unique<QSpinBox>(configuration).release();
  quantity->setObjectName("backtestQuantitySpinBox");
  quantity->setAccessibleName("Starter order quantity in shares");
  quantity->setRange(1, 1'000'000);
  quantity->setValue(10);

  auto *run = std::make_unique<QPushButton>(tr("Run Backtest"), configuration)
                  .release();
  run->setObjectName("backtestRunButton");
  run->setAccessibleName("Run backtest");
  run->setProperty("actionEmphasis", "primary");
  run->setProperty("dataSourceReady", true);
  run->setShortcut(QKeySequence{tr("Alt+R")});
  auto *verify =
      std::make_unique<QPushButton>(tr("Verify Reproducibility"), configuration)
          .release();
  verify->setObjectName("backtestVerifyReproducibilityButton");
  verify->setAccessibleName(tr("Verify Python Script reproducibility"));
  verify->setProperty("actionEmphasis", "secondary");
  auto *cancel =
      std::make_unique<QPushButton>(tr("Cancel"), configuration).release();
  cancel->setObjectName("backtestCancelOperationButton");
  cancel->setAccessibleName(tr("Cancel Backtest or verification"));
  cancel->setProperty("actionEmphasis", "secondary");
  cancel->setEnabled(false);
  verify->setVisible(false);

  form->addWidget(makeLabel(tr("Symbol"), "backtestSymbolLabel", configuration),
                  0, 0);
  form->addWidget(symbol, 0, 1);
  form->addWidget(
      makeLabel(tr("Strategy"), "backtestStrategyLabel", configuration), 0, 2);
  form->addWidget(strategyCombo, 0, 3);
  form->addWidget(
      makeLabel(tr("Capital"), "backtestCapitalLabel", configuration), 0, 4);
  form->addWidget(capital, 0, 5);
  form->addWidget(makeLabel(tr("Start"), "backtestStartLabel", configuration),
                  1, 0);
  form->addWidget(start, 1, 1);
  form->addWidget(makeLabel(tr("End"), "backtestEndLabel", configuration), 1,
                  2);
  form->addWidget(end, 1, 3);
  form->addWidget(
      makeLabel(tr("Shares"), "backtestQuantityLabel", configuration), 1, 4);
  form->addWidget(quantity, 1, 5);
  form->addWidget(run, 0, 6);
  form->addWidget(verify, 0, 7);
  form->addWidget(cancel, 1, 7);
  auto *sourceStatus =
      makeLabel(tr("Data source readiness is provided by the selected runner."),
                "backtestSourceStatusLabel", configuration);
  sourceStatus->setWordWrap(true);
  form->addWidget(sourceStatus, 2, 0, 1, 8);
  root->addWidget(configuration);

  auto *conditionEditor =
      std::make_unique<QGroupBox>(tr("Selectable conditions"), this).release();
  conditionEditor->setObjectName("backtestConditionEditorBox");
  conditionEditor->setAccessibleName("Selectable condition editor");
  auto *conditionLayout =
      std::make_unique<QGridLayout>(conditionEditor).release();

  auto *buyLogic = std::make_unique<QComboBox>(conditionEditor).release();
  buyLogic->setObjectName("backtestBuyLogicCombo");
  buyLogic->setAccessibleName("Buy condition logic");
  buyLogic->addItems({tr("Match ALL (AND)"), tr("Match ANY (OR)")});
  auto *buyMetric = std::make_unique<QComboBox>(conditionEditor).release();
  buyMetric->setObjectName("backtestBuyMetricCombo");
  buyMetric->setAccessibleName("Buy condition metric");
  addConditionMetricItems(buyMetric);
  auto *buyComparison = std::make_unique<QComboBox>(conditionEditor).release();
  buyComparison->setObjectName("backtestBuyComparisonCombo");
  buyComparison->setAccessibleName("Buy condition comparison");
  addComparisonItems(buyComparison);
  auto *buyThreshold =
      std::make_unique<QDoubleSpinBox>(conditionEditor).release();
  buyThreshold->setObjectName("backtestBuyThresholdSpinBox");
  buyThreshold->setAccessibleName("Buy condition threshold");
  buyThreshold->setRange(-1'000'000'000.0, 1'000'000'000.0);
  buyThreshold->setDecimals(4);
  buyThreshold->setValue(5.0);
  auto *buyPeriod = std::make_unique<QSpinBox>(conditionEditor).release();
  buyPeriod->setObjectName("backtestBuyPeriodSpinBox");
  buyPeriod->setAccessibleName("Buy indicator period");
  buyPeriod->setToolTip(
      tr("Indicator period; MACD uses this as its slow period."));
  buyPeriod->setRange(1, indicators::maximumIndicatorPeriod);
  buyPeriod->setValue(14);
  auto *buySecondEnabled =
      std::make_unique<QCheckBox>(tr("Add condition"), conditionEditor)
          .release();
  buySecondEnabled->setObjectName("backtestBuySecondEnabledCheckBox");
  buySecondEnabled->setAccessibleName("Add second buy condition");
  auto *buySecondMetric =
      std::make_unique<QComboBox>(conditionEditor).release();
  buySecondMetric->setObjectName("backtestBuySecondMetricCombo");
  buySecondMetric->setAccessibleName("Second buy condition metric");
  addConditionMetricItems(buySecondMetric);
  buySecondMetric->setCurrentText(tr("SMA"));
  auto *buySecondComparison =
      std::make_unique<QComboBox>(conditionEditor).release();
  buySecondComparison->setObjectName("backtestBuySecondComparisonCombo");
  buySecondComparison->setAccessibleName("Second buy condition comparison");
  addComparisonItems(buySecondComparison);
  auto *buySecondThreshold =
      std::make_unique<QDoubleSpinBox>(conditionEditor).release();
  buySecondThreshold->setObjectName("backtestBuySecondThresholdSpinBox");
  buySecondThreshold->setAccessibleName("Second buy condition threshold");
  buySecondThreshold->setRange(-1'000'000'000.0, 1'000'000'000.0);
  buySecondThreshold->setDecimals(4);
  buySecondThreshold->setValue(0.0);
  auto *buySecondPeriod = std::make_unique<QSpinBox>(conditionEditor).release();
  buySecondPeriod->setObjectName("backtestBuySecondPeriodSpinBox");
  buySecondPeriod->setAccessibleName("Second buy indicator period");
  buySecondPeriod->setToolTip(
      tr("Indicator period; MACD uses this as its slow period."));
  buySecondPeriod->setRange(1, indicators::maximumIndicatorPeriod);
  buySecondPeriod->setValue(14);

  auto *sellLogic = std::make_unique<QComboBox>(conditionEditor).release();
  sellLogic->setObjectName("backtestSellLogicCombo");
  sellLogic->setAccessibleName("Sell condition logic");
  sellLogic->addItems({tr("Match ALL (AND)"), tr("Match ANY (OR)")});
  auto *sellMetric = std::make_unique<QComboBox>(conditionEditor).release();
  sellMetric->setObjectName("backtestSellMetricCombo");
  sellMetric->setAccessibleName("Sell condition metric");
  addConditionMetricItems(sellMetric);
  auto *sellComparison = std::make_unique<QComboBox>(conditionEditor).release();
  sellComparison->setObjectName("backtestSellComparisonCombo");
  sellComparison->setAccessibleName("Sell condition comparison");
  addComparisonItems(sellComparison);
  sellComparison->setCurrentIndex(2);
  auto *sellThreshold =
      std::make_unique<QDoubleSpinBox>(conditionEditor).release();
  sellThreshold->setObjectName("backtestSellThresholdSpinBox");
  sellThreshold->setAccessibleName("Sell condition threshold");
  sellThreshold->setRange(-1'000'000'000.0, 1'000'000'000.0);
  sellThreshold->setDecimals(4);
  sellThreshold->setValue(-5.0);
  auto *sellPeriod = std::make_unique<QSpinBox>(conditionEditor).release();
  sellPeriod->setObjectName("backtestSellPeriodSpinBox");
  sellPeriod->setAccessibleName("Sell indicator period");
  sellPeriod->setToolTip(
      tr("Indicator period; MACD uses this as its slow period."));
  sellPeriod->setRange(1, indicators::maximumIndicatorPeriod);
  sellPeriod->setValue(14);
  auto *sellSecondEnabled =
      std::make_unique<QCheckBox>(tr("Add condition"), conditionEditor)
          .release();
  sellSecondEnabled->setObjectName("backtestSellSecondEnabledCheckBox");
  sellSecondEnabled->setAccessibleName("Add second sell condition");
  auto *sellSecondMetric =
      std::make_unique<QComboBox>(conditionEditor).release();
  sellSecondMetric->setObjectName("backtestSellSecondMetricCombo");
  sellSecondMetric->setAccessibleName("Second sell condition metric");
  addConditionMetricItems(sellSecondMetric);
  sellSecondMetric->setCurrentText(tr("SMA"));
  auto *sellSecondComparison =
      std::make_unique<QComboBox>(conditionEditor).release();
  sellSecondComparison->setObjectName("backtestSellSecondComparisonCombo");
  sellSecondComparison->setAccessibleName("Second sell condition comparison");
  addComparisonItems(sellSecondComparison);
  auto *sellSecondThreshold =
      std::make_unique<QDoubleSpinBox>(conditionEditor).release();
  sellSecondThreshold->setObjectName("backtestSellSecondThresholdSpinBox");
  sellSecondThreshold->setAccessibleName("Second sell condition threshold");
  sellSecondThreshold->setRange(-1'000'000'000.0, 1'000'000'000.0);
  sellSecondThreshold->setDecimals(4);
  sellSecondThreshold->setValue(0.0);
  auto *sellSecondPeriod =
      std::make_unique<QSpinBox>(conditionEditor).release();
  sellSecondPeriod->setObjectName("backtestSellSecondPeriodSpinBox");
  sellSecondPeriod->setAccessibleName("Second sell indicator period");
  sellSecondPeriod->setToolTip(
      tr("Indicator period; MACD uses this as its slow period."));
  sellSecondPeriod->setRange(1, indicators::maximumIndicatorPeriod);
  sellSecondPeriod->setValue(14);

  runState_->conditionControls = {
      .buy = {.logic = buyLogic,
              .metric = buyMetric,
              .comparison = buyComparison,
              .threshold = buyThreshold,
              .period = buyPeriod,
              .secondEnabled = buySecondEnabled,
              .secondMetric = buySecondMetric,
              .secondComparison = buySecondComparison,
              .secondThreshold = buySecondThreshold,
              .secondPeriod = buySecondPeriod},
      .sell = {.logic = sellLogic,
               .metric = sellMetric,
               .comparison = sellComparison,
               .threshold = sellThreshold,
               .period = sellPeriod,
               .secondEnabled = sellSecondEnabled,
               .secondMetric = sellSecondMetric,
               .secondComparison = sellSecondComparison,
               .secondThreshold = sellSecondThreshold,
               .secondPeriod = sellSecondPeriod},
  };

  conditionLayout->addWidget(
      makeLabel(tr("Buy logic"), "backtestBuyLogicLabel", conditionEditor), 0,
      0);
  conditionLayout->addWidget(buyLogic, 0, 1);
  conditionLayout->addWidget(buyMetric, 0, 2);
  conditionLayout->addWidget(buyComparison, 0, 3);
  conditionLayout->addWidget(buyThreshold, 0, 4);
  conditionLayout->addWidget(
      makeLabel(tr("Period"), "backtestBuyPeriodLabel", conditionEditor), 0, 5);
  conditionLayout->addWidget(buyPeriod, 0, 6);
  conditionLayout->addWidget(buySecondEnabled, 1, 1);
  conditionLayout->addWidget(buySecondMetric, 1, 2);
  conditionLayout->addWidget(buySecondComparison, 1, 3);
  conditionLayout->addWidget(buySecondThreshold, 1, 4);
  conditionLayout->addWidget(buySecondPeriod, 1, 6);

  conditionLayout->addWidget(
      makeLabel(tr("Sell logic"), "backtestSellLogicLabel", conditionEditor), 2,
      0);
  conditionLayout->addWidget(sellLogic, 2, 1);
  conditionLayout->addWidget(sellMetric, 2, 2);
  conditionLayout->addWidget(sellComparison, 2, 3);
  conditionLayout->addWidget(sellThreshold, 2, 4);
  conditionLayout->addWidget(
      makeLabel(tr("Period"), "backtestSellPeriodLabel", conditionEditor), 2,
      5);
  conditionLayout->addWidget(sellPeriod, 2, 6);
  conditionLayout->addWidget(sellSecondEnabled, 3, 1);
  conditionLayout->addWidget(sellSecondMetric, 3, 2);
  conditionLayout->addWidget(sellSecondComparison, 3, 3);
  conditionLayout->addWidget(sellSecondThreshold, 3, 4);
  conditionLayout->addWidget(sellSecondPeriod, 3, 6);
  conditionEditor->setVisible(false);
  root->addWidget(conditionEditor);

  connectConditionControls();

  auto *status = makeLabel(tr("Ready to run"), "backtestStatusLabel", this);
  root->addWidget(status);
  auto *diagnosticsBox =
      std::make_unique<QGroupBox>(tr("Diagnostics"), this).release();
  diagnosticsBox->setObjectName("backtestDiagnosticsBox");
  diagnosticsBox->setAccessibleName(tr("Backtest diagnostics"));
  diagnosticsBox->setCheckable(true);
  diagnosticsBox->setChecked(false);
  auto *diagnosticsLayout =
      std::make_unique<QVBoxLayout>(diagnosticsBox).release();
  auto *strategyDiagnostics =
      std::make_unique<QPlainTextEdit>(diagnosticsBox).release();
  strategyDiagnostics->setObjectName("backtestStrategyDiagnostics");
  strategyDiagnostics->setAccessibleName(tr("Backtest run diagnostics"));
  strategyDiagnostics->setReadOnly(true);
  strategyDiagnostics->setMaximumHeight(110);
  strategyDiagnostics->setVisible(false);
  QObject::connect(diagnosticsBox, &QGroupBox::toggled, strategyDiagnostics,
                   [strategyDiagnostics](const bool expanded) {
                     strategyDiagnostics->setVisible(expanded);
                   });
  diagnosticsLayout->addWidget(strategyDiagnostics);
  diagnosticsBox->setVisible(false);
  root->addWidget(diagnosticsBox);

  auto *saveActions = std::make_unique<QWidget>(this).release();
  saveActions->setObjectName("backtestSaveActions");
  saveActions->setAccessibleName("Backtest result save actions");
  auto *saveLayout = std::make_unique<QHBoxLayout>(saveActions).release();
  saveLayout->setContentsMargins(0, 0, 0, 0);
  auto *resultName = std::make_unique<QLineEdit>(saveActions).release();
  resultName->setObjectName("backtestResultNameEdit");
  resultName->setAccessibleName(tr("Result name (optional)"));
  resultName->setPlaceholderText(tr("Result name (optional)"));
  resultName->setMaxLength(160);
  resultName->setMinimumWidth(260);
  auto *saveResult =
      std::make_unique<QPushButton>(tr("Save Result"), saveActions).release();
  saveResult->setObjectName("backtestSaveResultButton");
  saveResult->setAccessibleName("Save Backtest result");
  saveResult->setProperty("actionEmphasis", "secondary");
  saveResult->setEnabled(false);
  auto *saveAndReplay =
      std::make_unique<QPushButton>(tr("Save && Replay"), saveActions)
          .release();
  saveAndReplay->setObjectName("backtestSaveAndReplayButton");
  saveAndReplay->setAccessibleName("Save Backtest result and open Replay");
  saveAndReplay->setProperty("actionEmphasis", "secondary");
  saveAndReplay->setEnabled(false);
  saveLayout->addWidget(resultName);
  saveLayout->addWidget(saveResult);
  saveLayout->addWidget(saveAndReplay);
  root->addWidget(saveActions, 0, Qt::AlignRight);

  auto *unsavedRuns =
      std::make_unique<QGroupBox>(tr("Unsaved Runs"), this).release();
  unsavedRuns->setObjectName("backtestUnsavedRunsBox");
  unsavedRuns->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
  unsavedRuns->setAccessibleName("Unsaved Backtest runs");
  auto *unsavedLayout = std::make_unique<QHBoxLayout>(unsavedRuns).release();
  auto *drafts = std::make_unique<QComboBox>(unsavedRuns).release();
  drafts->setObjectName("backtestUnsavedRunsCombo");
  drafts->setAccessibleName("Unsaved Backtest runs");
  drafts->setPlaceholderText(tr("No unsaved runs"));
  auto *refreshDrafts =
      std::make_unique<QPushButton>(tr("Refresh"), unsavedRuns).release();
  refreshDrafts->setObjectName("backtestRefreshUnsavedRunsButton");
  refreshDrafts->setAccessibleName("Refresh unsaved Backtest runs");
  auto *discardDraft =
      std::make_unique<QPushButton>(tr("Discard Draft"), unsavedRuns).release();
  discardDraft->setObjectName("backtestDiscardDraftButton");
  discardDraft->setAccessibleName("Discard selected Backtest draft");
  discardDraft->setEnabled(false);
  unsavedLayout->addWidget(drafts, 1);
  unsavedLayout->addWidget(refreshDrafts);
  unsavedLayout->addWidget(discardDraft);
  root->addWidget(unsavedRuns);
  auto *recoveryNotices = std::make_unique<ResultRecoveryNoticeLabel>(
                              "backtestRecoveryNoticesLabel", this)
                              .release();
  root->addWidget(recoveryNotices);

  auto *summary =
      std::make_unique<QGroupBox>(tr("Result summary"), this).release();
  summary->setObjectName("backtestSummaryBox");
  summary->setAccessibleName("Backtest result summary");
  summary->setVisible(false);
  auto *summaryLayout = std::make_unique<QGridLayout>(summary).release();
  auto *cash = makeLabel(tr("Cash: --"), "backtestCashLabel", summary);
  auto *position =
      makeLabel(tr("Position: --"), "backtestPositionLabel", summary);
  auto *market =
      makeLabel(tr("Market value: --"), "backtestMarketValueLabel", summary);
  auto *equity = makeLabel(tr("Equity: --"), "backtestEquityLabel", summary);
  auto *pnl = makeLabel(tr("PnL: --"), "backtestPnlLabel", summary);
  auto *bars = makeLabel(tr("Bars: --"), "backtestBarsLabel", summary);
  summaryLayout->addWidget(equity, 0, 0);
  summaryLayout->addWidget(pnl, 0, 1);
  summaryLayout->addWidget(cash, 1, 0);
  summaryLayout->addWidget(position, 1, 1);
  summaryLayout->addWidget(market, 1, 2);
  summaryLayout->addWidget(bars, 2, 0);
  root->addWidget(summary);

  auto *emptyState = makeLabel(tr("Run a Backtest to see fill activity."),
                               "backtestTradeLogEmptyStateLabel", this);
  emptyState->setAccessibleName(tr("Backtest fill log empty state"));
  emptyState->setAlignment(Qt::AlignCenter);
  emptyState->setWordWrap(true);
  emptyState->setMinimumHeight(48);
  emptyState->setMaximumHeight(64);
  root->addWidget(emptyState);

  auto *tradeLog = std::make_unique<QTableView>(this).release();
  tradeLog->setObjectName("backtestTradeLogTable");
  tradeLog->setAccessibleName("Backtest fill log");
  runState_->fillModel =
      std::make_unique<BacktestFillModel>(tradeLog).release();
  tradeLog->setModel(runState_->fillModel);
  tradeLog->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  tradeLog->verticalHeader()->hide();
  tradeLog->setEditTriggers(QAbstractItemView::NoEditTriggers);
  tradeLog->setSelectionMode(QAbstractItemView::NoSelection);
  tradeLog->setVisible(false);
  root->addWidget(tradeLog, 1);

  auto *watcher = &runState_->watcher;
  auto *verificationWatcher = &runState_->verificationWatcher;
  auto *publishWatcher = &runState_->publishWatcher;
  auto *draftListWatcher = &runState_->draftListWatcher;
  auto *discardWatcher = &runState_->discardWatcher;

  const auto draftControls = DraftActionWidgets{
      .owner = this,
      .run = run,
      .saveResult = saveResult,
      .saveAndReplay = saveAndReplay,
      .resultName = resultName,
      .refreshDrafts = refreshDrafts,
      .discardDraft = discardDraft,
      .drafts = drafts,
      .recoveryNotices = recoveryNotices,
      .status = status,
      .runWatcher = watcher,
      .verificationWatcher = verificationWatcher,
      .draftListWatcher = draftListWatcher,
      .publishWatcher = publishWatcher,
      .discardWatcher = discardWatcher,
      .cancellation = &runState_->draftCancellation,
      .openAfterPublish = &runState_->openAfterPublish,
  };
  const auto beginDraftRefresh =
      connectDraftListing(draftControls, std::move(draftLister));
  connectDraftDiscard(draftControls, std::move(draftDiscarder),
                      beginDraftRefresh);
  connectDraftPublish(draftControls, std::move(publisher), beginDraftRefresh);
  connectOperationControls(std::move(runner), beginDraftRefresh);
  beginDraftRefresh();
}

void BacktestTab::connectConditionControls() {
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  const auto &buy = runState_->conditionControls.buy;
  const auto &sell = runState_->conditionControls.sell;

  const auto setSecondConditionEnabled =
      [](const bool enabled, QComboBox *metric, QComboBox *comparison,
         QDoubleSpinBox *threshold, QSpinBox *period) {
        metric->setEnabled(enabled);
        comparison->setEnabled(enabled);
        threshold->setEnabled(enabled);
        period->setEnabled(enabled);
        updateMetricDisplay(metric, threshold, period, comparison);
      };
  const auto connectMetricDisplay = [this](QComboBox *metric,
                                           QComboBox *comparison,
                                           QDoubleSpinBox *threshold,
                                           QSpinBox *period) {
    const auto refresh = [metric, comparison, threshold, period] {
      updateMetricDisplay(metric, threshold, period, comparison);
    };
    QObject::connect(metric, qOverload<int>(&QComboBox::currentIndexChanged),
                     this, [refresh](int) { refresh(); });
    refresh();
  };
  const auto connectRow = [this, &connectMetricDisplay,
                           &setSecondConditionEnabled](
                              const ConditionRowControls &row) {
    connectMetricDisplay(row.metric, row.comparison, row.threshold, row.period);
    connectMetricDisplay(row.secondMetric, row.secondComparison,
                         row.secondThreshold, row.secondPeriod);
    setSecondConditionEnabled(false, row.secondMetric, row.secondComparison,
                              row.secondThreshold, row.secondPeriod);
    auto *secondMetric = row.secondMetric;
    auto *secondComparison = row.secondComparison;
    auto *secondThreshold = row.secondThreshold;
    auto *secondPeriod = row.secondPeriod;
    QObject::connect(row.secondEnabled, &QCheckBox::toggled, this,
                     [setSecondConditionEnabled, secondMetric, secondComparison,
                      secondThreshold, secondPeriod](const bool enabled) {
                       setSecondConditionEnabled(enabled, secondMetric,
                                                 secondComparison,
                                                 secondThreshold, secondPeriod);
                     });
  };
  connectRow(buy);
  connectRow(sell);
  QObject::connect(strategyCombo,
                   qOverload<int>(&QComboBox::currentIndexChanged), this,
                   &BacktestTab::handleStrategySelectionChanged);
}

void BacktestTab::connectOperationControls(
    BacktestRunner runner, const std::function<void()> &beginDraftRefresh) {
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  QObject::connect(
      &runState_->watcher, &QFutureWatcher<RunState::BacktestResult>::finished,
      this,
      [this, beginDraftRefresh] { handleBacktestFinished(beginDraftRefresh); });
  QObject::connect(verify, &QPushButton::clicked, this,
                   &BacktestTab::handleVerificationRequested);
  QObject::connect(this, &BacktestTab::verificationProgressUpdated, this,
                   &BacktestTab::showVerificationProgress,
                   Qt::QueuedConnection);
  QObject::connect(&runState_->verificationWatcher,
                   &QFutureWatcher<RunState::VerificationResult>::finished,
                   this, [this, beginDraftRefresh] {
                     handleVerificationFinished(beginDraftRefresh);
                   });
  QObject::connect(cancel, &QPushButton::clicked, this,
                   &BacktestTab::handleCancelRequested);
  QObject::connect(
      run, &QPushButton::clicked, this,
      [this, runner = std::move(runner)] { handleBacktestRequested(runner); });
}

void BacktestTab::handleStrategySelectionChanged(const int index) {
  const auto operationActive = runState_->watcher.isRunning() ||
                               runState_->verificationWatcher.isRunning();
  auto *conditionEditor = findChild<QGroupBox *>("backtestConditionEditorBox");
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  auto *quantity = findChild<QSpinBox *>("backtestQuantitySpinBox");
  conditionEditor->setVisible(index == 1);
  verify->setVisible(index == 2);
  verify->setEnabled(!operationActive && index == 2 &&
                     runState_->dataSourceReady &&
                     static_cast<bool>(runState_->verificationRunner));
  strategyCombo->setEnabled(!operationActive);
  quantity->setEnabled(index != 2);
  quantity->setAccessibleName(index == 2
                                  ? tr("Unused for Python Script")
                                  : tr("Starter order quantity in shares"));
}

void BacktestTab::handleBacktestFinished(
    const std::function<void()> &beginDraftRefresh) {
  if (runState_->executionSlot != nullptr) {
    runState_->executionSlot->release(this);
  }
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *status = findChild<QLabel *>("backtestStatusLabel");
  auto *cash = findChild<QLabel *>("backtestCashLabel");
  auto *position = findChild<QLabel *>("backtestPositionLabel");
  auto *market = findChild<QLabel *>("backtestMarketValueLabel");
  auto *equity = findChild<QLabel *>("backtestEquityLabel");
  auto *pnl = findChild<QLabel *>("backtestPnlLabel");
  auto *bars = findChild<QLabel *>("backtestBarsLabel");
  auto *tradeLog = findChild<QTableView *>("backtestTradeLogTable");
  auto *summary = findChild<QGroupBox *>("backtestSummaryBox");
  auto *emptyState = findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  auto *drafts = findChild<QComboBox *>("backtestUnsavedRunsCombo");
  auto *saveResult = findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay = findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *discardDraft = findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *strategyDiagnostics =
      findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *diagnosticsBox = findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");

  run->setEnabled(runState_->dataSourceReady);
  strategyCombo->setEnabled(true);
  cancel->setEnabled(false);
  setActionEmphasis(*run, QStringLiteral("primary"));
  setActionEmphasis(*cancel, QStringLiteral("secondary"));
  verify->setEnabled(strategyCombo->currentIndex() == 2 &&
                     runState_->dataSourceReady &&
                     static_cast<bool>(runState_->verificationRunner));
  auto result = runState_->watcher.result();
  if (!result.ok()) {
    const auto message = QString::fromStdString(result.error().message);
    setLabelText(status, tr("Cannot run — %1").arg(message));
    showDiagnostics(*diagnosticsBox, *strategyDiagnostics, message);
    summary->setVisible(false);
    tradeLog->setVisible(false);
    setLabelText(
        emptyState,
        tr("No fills were recorded because this Backtest did not complete."));
    emptyState->setVisible(true);
    if (runState_->runFromStrategy) {
      runState_->runFromStrategy = false;
      emit pythonRunUpdated(status->text(), false, message);
    }
    beginDraftRefresh();
    return;
  }

  auto snapshot = std::move(result).value();
  auto diagnostics = QString{};
  for (const auto &message : snapshot.strategyDiagnostics) {
    if (!diagnostics.isEmpty()) {
      diagnostics.append('\n');
    }
    diagnostics.append(displayStrategyDiagnostic(message));
  }
  if (!snapshot.terminalReason.empty()) {
    if (!diagnostics.isEmpty()) {
      diagnostics.append('\n');
    }
    diagnostics.append(QString::fromStdString(snapshot.terminalReason));
  }
  if (snapshot.reproducibilityVerified) {
    diagnostics.append(tr("\nReproducibility: verified"));
  }
  if (!snapshot.reproducibilityDiagnostic.empty()) {
    if (!diagnostics.isEmpty()) {
      diagnostics.append('\n');
    }
    diagnostics.append(
        tr("Reproducibility status unavailable: %1")
            .arg(QString::fromStdString(snapshot.reproducibilityDiagnostic)));
  }
  showDiagnostics(*diagnosticsBox, *strategyDiagnostics, diagnostics);
  const auto resultId = QString::fromStdString(snapshot.resultId);
  if (!resultId.isEmpty()) {
    saveResult->setProperty("resultId", resultId);
    auto draftIndex = drafts->findData(resultId);
    if (draftIndex < 0) {
      drafts->addItem(resultId, resultId);
      draftIndex = drafts->count() - 1;
    }
    drafts->setCurrentIndex(draftIndex);
    saveResult->setEnabled(true);
    saveAndReplay->setEnabled(true);
    discardDraft->setEnabled(true);
    setActionEmphasis(*run, QStringLiteral("secondary"));
    setActionEmphasis(*saveAndReplay, QStringLiteral("primary"));
  }
  setLabelText(status,
               snapshot.status == results::RunStatus::completed
                   ? statusText(snapshot.outcome, runState_->strategyMode)
                   : tr("Backtest %1").arg(runStatusText(snapshot.status)));
  setLabelText(cash, tr("Cash: %1").arg(formatMoney(snapshot.cash)));
  setLabelText(position,
               tr("Position: %1 shares").arg(snapshot.positionShares));
  setLabelText(market,
               tr("Market value: %1").arg(formatMoney(snapshot.marketValue)));
  setLabelText(equity, tr("Equity: %1").arg(formatMoney(snapshot.equity)));
  setLabelText(pnl, tr("PnL: %1").arg(formatMoney(snapshot.pnl)));
  setLabelText(bars, tr("Bars: %1").arg(snapshot.barsProcessed));
  summary->setVisible(true);
  setSummaryEmphasis(*equity, SummaryEmphasis::primary,
                     tr("Primary result metric: final equity."));
  setSummaryEmphasis(*pnl, SummaryEmphasis::primary,
                     tr("Primary result metric: profit and loss."));
  setSummaryEmphasis(*cash, SummaryEmphasis::secondary,
                     tr("Secondary result metric: remaining cash."));
  setSummaryEmphasis(*position, SummaryEmphasis::secondary,
                     tr("Secondary result metric: held shares."));
  setSummaryEmphasis(*market, SummaryEmphasis::secondary,
                     tr("Secondary result metric: position market value."));
  setSummaryEmphasis(*bars, SummaryEmphasis::secondary,
                     tr("Secondary result metric: processed market bars."));

  if (snapshot.fills.empty()) {
    tradeLog->setVisible(false);
    setLabelText(emptyState, tr("No fills were generated by this Backtest."));
    emptyState->setVisible(true);
  } else {
    emptyState->setVisible(false);
    tradeLog->setVisible(true);
  }

  runState_->fillModel->replaceFills(std::move(snapshot.fills));
  if (runState_->runFromStrategy) {
    runState_->runFromStrategy = false;
    emit pythonRunUpdated(status->text(), false, diagnostics);
  }
}

std::optional<bindings::PythonStrategyConfiguration>
BacktestTab::currentPythonStrategyDraft() {
  if (runState_->pythonSourceUtf8.isEmpty() ||
      runState_->pythonParametersJson.isEmpty()) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Choose a Python Script draft first"));
    return std::nullopt;
  }
  auto configuration = bindings::PythonStrategyConfiguration{
      .sourceUtf8 = runState_->pythonSourceUtf8.toStdString(),
      .canonicalParametersJson = runState_->pythonParametersJson.toStdString(),
      .sourceConsentGranted = true,
  };
  if (!ensurePythonConsent(configuration, runState_->consentProvider)) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Consent was not granted"));
    return std::nullopt;
  }
  return configuration;
}

bindings::BacktestConfiguration
BacktestTab::backtestConfigurationFromWidgets() const {
  auto *symbol = findChild<QComboBox *>("backtestSymbolCombo");
  auto *start = findChild<QDateEdit *>("backtestStartDateEdit");
  auto *end = findChild<QDateEdit *>("backtestEndDateEdit");
  auto *capital = findChild<QDoubleSpinBox *>("backtestInitialCapitalSpinBox");
  auto *quantity = findChild<QSpinBox *>("backtestQuantitySpinBox");
  return bindings::BacktestConfiguration{
      .symbol = symbol->currentText(),
      .schema = "ohlcv-1h",
      .startDate = start->date(),
      .endDate = end->date(),
      .initialCapital = capital->value(),
      .quantityShares = quantity->value(),
      .selectableStrategy = {},
      .snapshotId = runState_->snapshotId,
  };
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

void BacktestTab::addSelectableConditions(
    bindings::BacktestConfiguration &configuration) {
  const auto &controls = runState_->conditionControls;
  configuration.selectableStrategy = strategy::SelectableStrategyPlan{
      .buy = makeConditionGroup(controls.buy),
      .sell = makeConditionGroup(controls.sell),
  };
}

void BacktestTab::resetBacktestView() {
  auto *tradeLog = findChild<QTableView *>("backtestTradeLogTable");
  runState_->fillModel->replaceFills({});
  tradeLog->setVisible(false);
  auto *summary = findChild<QGroupBox *>("backtestSummaryBox");
  summary->setVisible(false);
  auto *emptyState = findChild<QLabel *>("backtestTradeLogEmptyStateLabel");
  setLabelText(
      emptyState,
      tr("Running… fill activity will appear when the run completes."));
  emptyState->setVisible(true);
  setLabelText(findChild<QLabel *>("backtestStatusLabel"), tr("Running…"));
  showDiagnostics(*findChild<QGroupBox *>("backtestDiagnosticsBox"),
                  *findChild<QPlainTextEdit *>("backtestStrategyDiagnostics"),
                  QString{});
  setLabelText(findChild<QLabel *>("backtestCashLabel"), tr("Cash: --"));
  setLabelText(findChild<QLabel *>("backtestPositionLabel"),
               tr("Position: --"));
  setLabelText(findChild<QLabel *>("backtestMarketValueLabel"),
               tr("Market value: --"));
  setLabelText(findChild<QLabel *>("backtestEquityLabel"), tr("Equity: --"));
  setLabelText(findChild<QLabel *>("backtestPnlLabel"), tr("PnL: --"));
  setLabelText(findChild<QLabel *>("backtestBarsLabel"), tr("Bars: --"));
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  auto *saveResult = findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay = findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *discardDraft = findChild<QPushButton *>("backtestDiscardDraftButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  run->setEnabled(false);
  verify->setEnabled(false);
  strategyCombo->setEnabled(false);
  cancel->setEnabled(true);
  setActionEmphasis(*run, QStringLiteral("secondary"));
  setActionEmphasis(*cancel, QStringLiteral("primary"));
  saveResult->setEnabled(false);
  saveResult->setProperty("resultId", QString{});
  setActionEmphasis(*saveResult, QStringLiteral("secondary"));
  saveAndReplay->setEnabled(false);
  setActionEmphasis(*saveAndReplay, QStringLiteral("secondary"));
  discardDraft->setEnabled(false);
}

void BacktestTab::startBacktest(bindings::BacktestConfiguration configuration,
                                const BacktestRunner &runner) {
  if (runState_->executionSlot != nullptr &&
      !runState_->executionSlot->tryAcquire(this)) {
    setLabelText(
        findChild<QLabel *>("backtestStatusLabel"),
        tr("Cannot run — another Backtest or Simulated Trading session "
           "is using the execution slot"));
    return;
  }
  resetBacktestView();
  if (runState_->runFromStrategy) {
    runState_->strategyRunStarted = true;
  }
  runState_->strategyMode = RunStrategy::starter;
  if (configuration.pythonStrategy.has_value()) {
    runState_->strategyMode = RunStrategy::python;
  } else if (configuration.selectableStrategy.has_value()) {
    runState_->strategyMode = RunStrategy::selectable;
  }
  runState_->cancellation = core::CancellationSource{};
  const auto cancellation = runState_->cancellation.token();
  runState_->watcher.setFuture(
      QtConcurrent::run([runner, configuration = std::move(configuration),
                         cancellation]() mutable {
        try {
          return runner(configuration, cancellation);
        } catch (const std::exception &error) {
          return workerFailure<bindings::BacktestSnapshot>(
              WorkerFailureMessage{"backtest worker failed: ", error.what()});
        } catch (...) {
          return workerFailure<bindings::BacktestSnapshot>(
              "backtest worker failed");
        }
      }));
}

void BacktestTab::handleBacktestRequested(const BacktestRunner &runner) {
  if (runState_->watcher.isRunning() ||
      runState_->verificationWatcher.isRunning()) {
    return;
  }
  if (!runState_->dataSourceReady) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Cannot run — verify or configure a data snapshot first"));
    return;
  }
  auto *symbol = findChild<QComboBox *>("backtestSymbolCombo");
  if (!internal::commitSymbolInput(*symbol)) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Select a symbol available in the data snapshot."));
    return;
  }
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  auto pythonStrategy = std::optional<bindings::PythonStrategyConfiguration>{};
  if (strategyCombo->currentIndex() == 2) {
    pythonStrategy = currentPythonStrategyDraft();
    if (!pythonStrategy.has_value()) {
      return;
    }
  }

  auto configuration = backtestConfigurationFromWidgets();
  configuration.pythonStrategy = std::move(pythonStrategy);
  if (strategyCombo->currentIndex() == 1) {
    addSelectableConditions(configuration);
  }
  startBacktest(std::move(configuration), runner);
}

void BacktestTab::handleVerificationRequested() {
  if (runState_->watcher.isRunning() ||
      runState_->verificationWatcher.isRunning()) {
    return;
  }
  auto *symbol = findChild<QComboBox *>("backtestSymbolCombo");
  if (!internal::commitSymbolInput(*symbol)) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Select a symbol available in the data snapshot."));
    return;
  }
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  if (strategyCombo->currentIndex() != 2) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Choose a Python Script draft first"));
    return;
  }
  if (!runState_->verificationRunner) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Managed reproducibility verification is unavailable"));
    return;
  }
  const auto pythonStrategy = currentPythonStrategyDraft();
  if (!pythonStrategy.has_value()) {
    return;
  }
  auto configuration = backtestConfigurationFromWidgets();
  configuration.pythonStrategy = pythonStrategy;
  if (runState_->executionSlot != nullptr &&
      !runState_->executionSlot->tryAcquire(this)) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Cannot verify — another Backtest or Simulated Trading "
                    "session is using the execution slot"));
    return;
  }
  showDiagnostics(*findChild<QGroupBox *>("backtestDiagnosticsBox"),
                  *findChild<QPlainTextEdit *>("backtestStrategyDiagnostics"),
                  QString{});
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  auto *saveResult = findChild<QPushButton *>("backtestSaveResultButton");
  auto *saveAndReplay = findChild<QPushButton *>("backtestSaveAndReplayButton");
  auto *discardDraft = findChild<QPushButton *>("backtestDiscardDraftButton");
  run->setEnabled(false);
  verify->setEnabled(false);
  strategyCombo->setEnabled(false);
  cancel->setEnabled(true);
  saveResult->setEnabled(false);
  saveAndReplay->setEnabled(false);
  discardDraft->setEnabled(false);
  setActionEmphasis(*run, QStringLiteral("secondary"));
  setActionEmphasis(*cancel, QStringLiteral("primary"));
  setActionEmphasis(*saveAndReplay, QStringLiteral("secondary"));
  setLabelText(findChild<QLabel *>("backtestStatusLabel"),
               tr("Starting reproducibility verification…"));

  runState_->cancellation = core::CancellationSource{};
  const auto cancellation = runState_->cancellation.token();
  const auto runner = runState_->verificationRunner;
  const auto guardedThis = std::make_shared<QPointer<BacktestTab>>(this);
  runState_->verificationWatcher.setFuture(
      QtConcurrent::run([runner, configuration = std::move(configuration),
                         cancellation, guardedThis]() noexcept {
        const auto observe =
            [guardedThis](
                const results::VerificationEvidence &evidence) noexcept {
              try {
                if (!guardedThis->isNull()) {
                  emit(*guardedThis)
                      ->verificationProgressUpdated(
                          verificationStatusText(evidence));
                }
              } catch (const std::exception &error) {
                qWarning() << "Unable to publish verification progress:"
                           << error.what();
              } catch (...) {
                qWarning() << "Unable to publish verification progress";
              }
            };
        try {
          return runner(configuration, cancellation, observe);
        } catch (const std::exception &error) {
          return workerFailure<results::VerificationEvidence>(
              WorkerFailureMessage{"verification worker failed: ",
                                   error.what()});
        } catch (...) {
          return workerFailure<results::VerificationEvidence>(
              "verification worker failed");
        }
      }));
}

void BacktestTab::handleVerificationFinished(
    const std::function<void()> &beginDraftRefresh) {
  if (runState_->executionSlot != nullptr) {
    runState_->executionSlot->release(this);
  }
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  auto *status = findChild<QLabel *>("backtestStatusLabel");
  auto *strategyDiagnostics =
      findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *diagnosticsBox = findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  run->setEnabled(runState_->dataSourceReady);
  strategyCombo->setEnabled(true);
  cancel->setEnabled(false);
  setActionEmphasis(*run, QStringLiteral("primary"));
  setActionEmphasis(*cancel, QStringLiteral("secondary"));
  verify->setEnabled(strategyCombo->currentIndex() == 2 &&
                     runState_->dataSourceReady &&
                     static_cast<bool>(runState_->verificationRunner));
  const auto result = runState_->verificationWatcher.result();
  if (!result.ok()) {
    const auto message = QString::fromStdString(result.error().message);
    setLabelText(status,
                 tr("Verification could not complete — %1").arg(message));
    showDiagnostics(*diagnosticsBox, *strategyDiagnostics, message);
    beginDraftRefresh();
    return;
  }
  const auto &evidence = result.value();
  setLabelText(status, verificationStatusText(evidence));
  auto diagnostics = tr("Verification ID: %1")
                         .arg(QString::fromStdString(evidence.verificationId));
  for (const auto &attempt : evidence.attempts) {
    diagnostics.append(
        tr("\nAttempt %1: ").arg(static_cast<qulonglong>(attempt.ordinal)));
    if (attempt.resultId.has_value()) {
      diagnostics.append(QString::fromStdString(*attempt.resultId));
    }
    if (attempt.error.has_value()) {
      diagnostics.append(QString{" — %1: %2"}.arg(
          QString::fromStdString(attempt.error->code),
          QString::fromStdString(attempt.error->message)));
    }
    if (attempt.terminalStatus.has_value()) {
      diagnostics.append(
          tr(" (%1)").arg(runStatusText(*attempt.terminalStatus)));
    }
  }
  showDiagnostics(*diagnosticsBox, *strategyDiagnostics, diagnostics);
  beginDraftRefresh();
}

void BacktestTab::handleCancelRequested() {
  if (!runState_->watcher.isRunning() &&
      !runState_->verificationWatcher.isRunning()) {
    return;
  }
  runState_->cancellation.requestCancellation();
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  cancel->setEnabled(false);
  setActionEmphasis(*cancel, QStringLiteral("secondary"));
  setLabelText(findChild<QLabel *>("backtestStatusLabel"),
               tr("Cancellation requested…"));
}

void BacktestTab::showVerificationProgress(const QString &statusText) {
  if (auto *label = findChild<QLabel *>("backtestStatusLabel")) {
    setLabelText(label, statusText);
  }
}

BacktestTab::~BacktestTab() = default;

void BacktestTab::runPythonStrategy(QString sourceUtf8,
                                    QString canonicalParametersJson) {
  if (runState_->watcher.isRunning() ||
      runState_->verificationWatcher.isRunning()) {
    emit pythonRunUpdated(tr("Another Backtest is already running"), false, {});
    return;
  }
  if (!runState_->dataSourceReady) {
    emit pythonRunUpdated(
        tr("Cannot run — configure a data snapshot in Backtest first"), false,
        {});
    return;
  }
  auto *run = findChild<QPushButton *>("backtestRunButton");
  if (run == nullptr || !run->isEnabled()) {
    emit pythonRunUpdated(
        tr("Cannot run — another Backtest operation is active"), false, {});
    return;
  }
  auto *symbol = findChild<QComboBox *>("backtestSymbolCombo");
  symbol->setEditText(symbol->itemText(symbol->currentIndex()));
  setPythonStrategyDraft(std::move(sourceUtf8),
                         std::move(canonicalParametersJson));
  runState_->runFromStrategy = true;
  runState_->strategyRunStarted = false;
  run->click();
  auto *status = findChild<QLabel *>("backtestStatusLabel");
  if (!runState_->strategyRunStarted) {
    runState_->runFromStrategy = false;
  }
  emit pythonRunUpdated(status->text(), runState_->strategyRunStarted, {});
}

void BacktestTab::cancelPythonRun() {
  if (runState_->runFromStrategy) {
    handleCancelRequested();
  }
}

void BacktestTab::setPythonStrategyDraft(QString sourceUtf8,
                                         QString canonicalParametersJson) {
  runState_->pythonSourceUtf8 = std::move(sourceUtf8);
  runState_->pythonParametersJson = std::move(canonicalParametersJson);
  if (auto *strategy = findChild<QComboBox *>("backtestStrategyCombo")) {
    strategy->setCurrentIndex(2);
  }
  if (auto *status = findChild<QLabel *>("backtestStatusLabel")) {
    setLabelText(status, tr("Python Script draft is ready to run"));
  }
}

void BacktestTab::setVerificationRunner(VerificationRunner runner) {
  runState_->verificationRunner = std::move(runner);
  if (auto *verify =
          findChild<QPushButton *>("backtestVerifyReproducibilityButton")) {
    const auto *strategy = findChild<QComboBox *>("backtestStrategyCombo");
    verify->setEnabled(strategy != nullptr && strategy->currentIndex() == 2 &&
                       runState_->dataSourceReady &&
                       static_cast<bool>(runState_->verificationRunner));
  }
}

void BacktestTab::setExecutionSlot(std::shared_ptr<ExecutionSlot> slot) {
  runState_->executionSlot = std::move(slot);
  runState_->slotOwner = this;
}

void BacktestTab::setConsentProvider(ConsentProvider provider) {
  runState_->consentProvider = std::move(provider);
}

} // namespace bte::frontend

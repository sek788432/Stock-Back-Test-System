#include "Bte/Frontend/BacktestTab.h"

#include "ResultRecoveryNoticeLabel.h"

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
#include <QSettings>
#include <QStandardPaths>
#include <QString>
#include <QStyle>
#include <QTableWidget>
#include <QToolButton>
#include <QVariant>
#include <QtConcurrentRun>
#include <QtCore/Qt>
#include <QtCore/qbytearray.h>
#include <QtCore/qchar.h>
#include <QtCore/qtenvironmentvariables.h>
#include <QtCore/qtimezone.h>
#include <QtGlobal>
#include <QtGui/qkeysequence.h>
#include <algorithm>

#include <chrono>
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

QTableWidgetItem *makeItem(const QString &text) {
  return std::make_unique<QTableWidgetItem>(text).release();
}

enum class RunStrategy : std::uint8_t { starter, selectable, python };

QString statusText(const bindings::BacktestOutcome outcome,
                   const RunStrategy mode) {
  if (mode == RunStrategy::python) {
    switch (outcome) {
    case bindings::BacktestOutcome::filled:
      return BacktestTab::tr("Completed — Python strategy");
    case bindings::BacktestOutcome::rejectedInsufficientCash:
      return BacktestTab::tr(
          "Completed — Python order rejected: insufficient cash");
    case bindings::BacktestOutcome::cancelledNoFutureMarketData:
      return BacktestTab::tr(
          "Completed — Python order cancelled: no future market data");
    default:
      return BacktestTab::tr("Completed — Python strategy submitted no orders");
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

void addConditionMetricItems(QComboBox *combo) {
  const auto add = [combo](const QString &text, const ConditionMetric metric) {
    combo->addItem(text, static_cast<int>(metric));
  };
  add(BacktestTab::tr("Close change %"), ConditionMetric::closeChangePercent);
  add(BacktestTab::tr("Previous data-day close change %"),
      ConditionMetric::previousDataDayCloseChangePercent);
  add(BacktestTab::tr("Up X% over selected period"),
      ConditionMetric::dataDayGainPercent);
  add(BacktestTab::tr("Down X% from period high"),
      ConditionMetric::periodHighDrawdownPercent);
  add(BacktestTab::tr("Up X% from period low"),
      ConditionMetric::periodLowReboundPercent);
  add(BacktestTab::tr("Break period high"), ConditionMetric::breakPeriodHigh);
  add(BacktestTab::tr("Break period low"), ConditionMetric::breakPeriodLow);
  add(BacktestTab::tr("Close"), ConditionMetric::close);
  add(BacktestTab::tr("SMA"), ConditionMetric::sma);
  add(BacktestTab::tr("EMA"), ConditionMetric::ema);
  add(BacktestTab::tr("WMA"), ConditionMetric::wma);
  add(BacktestTab::tr("RSI"), ConditionMetric::rsi);
  add(BacktestTab::tr("MACD histogram"), ConditionMetric::macdHistogram);
  add(BacktestTab::tr("Bollinger upper"), ConditionMetric::bollingerUpper);
  add(BacktestTab::tr("ATR"), ConditionMetric::atr);
  add(BacktestTab::tr("ADX"), ConditionMetric::adx);
  add(BacktestTab::tr("Stochastic %K"), ConditionMetric::stochasticPercentK);
  add(BacktestTab::tr("Donchian upper"), ConditionMetric::donchianUpper);
  add(BacktestTab::tr("VWAP"), ConditionMetric::vwap);
  add(BacktestTab::tr("OBV"), ConditionMetric::obv);
  add(BacktestTab::tr("ROC"), ConditionMetric::roc);
  add(BacktestTab::tr("Momentum"), ConditionMetric::momentum);
  add(BacktestTab::tr("True range"), ConditionMetric::trueRange);
  add(BacktestTab::tr("Volume"), ConditionMetric::volume);
}

void addComparisonItems(QComboBox *combo) {
  const auto add = [combo](const QString &text,
                           const strategy::Comparison comparison) {
    combo->addItem(text, static_cast<int>(comparison));
  };
  add(BacktestTab::tr("is greater than"), strategy::Comparison::greaterThan);
  add(BacktestTab::tr("is at least"), strategy::Comparison::greaterThanOrEqual);
  add(BacktestTab::tr("is less than"), strategy::Comparison::lessThan);
  add(BacktestTab::tr("is at most"), strategy::Comparison::lessThanOrEqual);
  add(BacktestTab::tr("equals"), strategy::Comparison::equal);
  add(BacktestTab::tr("does not equal"), strategy::Comparison::notEqual);
}

void updateComparisonItems(const ConditionMetric metric,
                           QComboBox *comparison) {
  const auto selectedComparison =
      static_cast<strategy::Comparison>(comparison->currentData().toInt());
  comparison->clear();
  if (metric == ConditionMetric::previousDataDayCloseChangePercent) {
    comparison->addItem(
        BacktestTab::tr("Down at least"),
        static_cast<int>(strategy::Comparison::lessThanOrEqual));
    comparison->addItem(
        BacktestTab::tr("Up at least"),
        static_cast<int>(strategy::Comparison::greaterThanOrEqual));
    const auto selectedIndex =
        comparison->findData(static_cast<int>(selectedComparison));
    comparison->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
    return;
  }

  if (metric == ConditionMetric::dataDayGainPercent ||
      metric == ConditionMetric::periodLowReboundPercent) {
    comparison->addItem(
        BacktestTab::tr("Up at least"),
        static_cast<int>(strategy::Comparison::greaterThanOrEqual));
    return;
  }
  if (metric == ConditionMetric::periodHighDrawdownPercent) {
    comparison->addItem(
        BacktestTab::tr("Down at least"),
        static_cast<int>(strategy::Comparison::greaterThanOrEqual));
    return;
  }
  if (metric == ConditionMetric::breakPeriodHigh) {
    comparison->addItem(BacktestTab::tr("Strictly above"),
                        static_cast<int>(strategy::Comparison::greaterThan));
    return;
  }
  if (metric == ConditionMetric::breakPeriodLow) {
    comparison->addItem(BacktestTab::tr("Strictly below"),
                        static_cast<int>(strategy::Comparison::greaterThan));
    return;
  }

  addComparisonItems(comparison);
  const auto selectedIndex =
      comparison->findData(static_cast<int>(selectedComparison));
  comparison->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
}

strategy::Condition makeCondition(const ConditionMetric metric,
                                  const strategy::Comparison comparison,
                                  const double threshold, const int period) {
  auto condition = strategy::Condition{
      .source = strategy::ConditionSource::indicator,
      .comparison = comparison,
      .threshold = threshold,
      .indicator =
          {
              .period = period,
          },
  };
  switch (metric) {
  case ConditionMetric::closeChangePercent:
    condition.source = strategy::ConditionSource::closeChangePercent;
    condition.thresholdDomain = indicators::NumericDomain::percent;
    break;
  case ConditionMetric::previousDataDayCloseChangePercent:
    condition.source =
        strategy::ConditionSource::previousDataDayCloseChangePercent;
    condition.thresholdDomain = indicators::NumericDomain::percent;
    condition.threshold = comparison == strategy::Comparison::lessThanOrEqual
                              ? -threshold
                              : threshold;
    break;
  case ConditionMetric::dataDayGainPercent:
    condition.source = strategy::ConditionSource::dataDayGainPercent;
    condition.thresholdDomain = indicators::NumericDomain::percent;
    condition.lookbackPeriod = period;
    condition.indicator = {};
    break;
  case ConditionMetric::periodHighDrawdownPercent:
    condition.source = strategy::ConditionSource::periodHighDrawdownPercent;
    condition.thresholdDomain = indicators::NumericDomain::percent;
    condition.lookbackPeriod = period;
    condition.indicator = {};
    break;
  case ConditionMetric::periodLowReboundPercent:
    condition.source = strategy::ConditionSource::periodLowReboundPercent;
    condition.thresholdDomain = indicators::NumericDomain::percent;
    condition.lookbackPeriod = period;
    condition.indicator = {};
    break;
  case ConditionMetric::breakPeriodHigh:
    condition.source = strategy::ConditionSource::breakPeriodHigh;
    condition.comparison = strategy::Comparison::greaterThan;
    condition.threshold = 0.0;
    condition.thresholdDomain = indicators::NumericDomain::scalar;
    condition.lookbackPeriod = period;
    condition.indicator = {};
    break;
  case ConditionMetric::breakPeriodLow:
    condition.source = strategy::ConditionSource::breakPeriodLow;
    condition.comparison = strategy::Comparison::greaterThan;
    condition.threshold = 0.0;
    condition.thresholdDomain = indicators::NumericDomain::scalar;
    condition.lookbackPeriod = period;
    condition.indicator = {};
    break;
  case ConditionMetric::close:
    condition.source = strategy::ConditionSource::barField;
    condition.barField = indicators::BarField::close;
    break;
  case ConditionMetric::sma:
    condition.indicator.kind = indicators::IndicatorKind::sma;
    break;
  case ConditionMetric::ema:
    condition.indicator.kind = indicators::IndicatorKind::ema;
    break;
  case ConditionMetric::wma:
    condition.indicator.kind = indicators::IndicatorKind::wma;
    break;
  case ConditionMetric::rsi:
    condition.indicator.kind = indicators::IndicatorKind::rsi;
    break;
  case ConditionMetric::macdHistogram: {
    const auto slowPeriod = std::max(period, 2);
    condition.indicator = {
        .kind = indicators::IndicatorKind::macd,
        .period = std::max(1, slowPeriod / 2),
        .secondaryPeriod = slowPeriod,
        .signalPeriod = std::max(1, slowPeriod / 3),
        .output = indicators::IndicatorOutput::histogram,
    };
    break;
  }
  case ConditionMetric::bollingerUpper:
    condition.indicator.kind = indicators::IndicatorKind::bollingerBands;
    condition.indicator.output = indicators::IndicatorOutput::upper;
    break;
  case ConditionMetric::atr:
    condition.indicator.kind = indicators::IndicatorKind::atr;
    break;
  case ConditionMetric::adx:
    condition.indicator.kind = indicators::IndicatorKind::adx;
    break;
  case ConditionMetric::stochasticPercentK:
    condition.indicator.kind = indicators::IndicatorKind::stochastic;
    condition.indicator.output = indicators::IndicatorOutput::percentK;
    break;
  case ConditionMetric::donchianUpper:
    condition.indicator.kind = indicators::IndicatorKind::donchian;
    condition.indicator.output = indicators::IndicatorOutput::upper;
    break;
  case ConditionMetric::vwap:
    condition.indicator.kind = indicators::IndicatorKind::vwap;
    break;
  case ConditionMetric::obv:
    condition.indicator.kind = indicators::IndicatorKind::obv;
    break;
  case ConditionMetric::roc:
    condition.indicator.kind = indicators::IndicatorKind::roc;
    break;
  case ConditionMetric::momentum:
    condition.indicator.kind = indicators::IndicatorKind::momentum;
    break;
  case ConditionMetric::trueRange:
    condition.indicator.kind = indicators::IndicatorKind::trueRange;
    break;
  case ConditionMetric::volume:
    condition.source = strategy::ConditionSource::barField;
    condition.barField = indicators::BarField::volume;
    break;
  }
  if (condition.source == strategy::ConditionSource::indicator) {
    condition.thresholdDomain =
        indicators::indicatorOutputDomain(condition.indicator);
  } else if (condition.source == strategy::ConditionSource::barField) {
    condition.thresholdDomain = indicators::indicatorOutputDomain({
        .kind = indicators::IndicatorKind::barField,
        .field = condition.barField,
    });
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

bool isHistoricalDataDayMetric(const ConditionMetric metric) noexcept {
  return metric == ConditionMetric::dataDayGainPercent ||
         metric == ConditionMetric::periodHighDrawdownPercent ||
         metric == ConditionMetric::periodLowReboundPercent ||
         metric == ConditionMetric::breakPeriodHigh ||
         metric == ConditionMetric::breakPeriodLow;
}

bool isBreakoutMetric(const ConditionMetric metric) noexcept {
  return metric == ConditionMetric::breakPeriodHigh ||
         metric == ConditionMetric::breakPeriodLow;
}

struct MetricDisplay {
  QString suffix;
  QString meaning;
  QString example;
  bool usesPeriod{false};
};

MetricDisplay displayFor(const ConditionMetric metric) {
  switch (metric) {
  case ConditionMetric::closeChangePercent:
    return {" %",
            BacktestTab::tr("Signed change from the previous actual bar close "
                            "in percent points."),
            BacktestTab::tr("Example: 5 means a 5% rise; -5 means a 5% fall."),
            false};
  case ConditionMetric::previousDataDayCloseChangePercent:
    return {" %",
            BacktestTab::tr(
                "Change from the previous CSV/UTC data day close, the last "
                "source close including extended-hours rows. The current UTC "
                "date is excluded. Down and Up thresholds are inclusive. "
                "Missing history does not match."),
            BacktestTab::tr(
                "Enter a positive percent magnitude, such as 5 for Down 5% "
                "or Up 5%."),
            false};
  case ConditionMetric::dataDayGainPercent:
    return {" %",
            BacktestTab::tr(
                "Compares the current close with the close exactly N "
                "available prior CSV/UTC data days earlier. Each data day "
                "uses its last source close including extended-hours rows. "
                "The current UTC date is excluded; missing history does not "
                "match."),
            BacktestTab::tr("Enter a positive percent magnitude."), true};
  case ConditionMetric::periodHighDrawdownPercent:
    return {" %",
            BacktestTab::tr(
                "Compares the current close with the highest source high in "
                "the prior N complete CSV/UTC data days, including "
                "extended-hours rows. The current UTC date is excluded; "
                "missing history does not match."),
            BacktestTab::tr("Enter a positive drawdown magnitude."), true};
  case ConditionMetric::periodLowReboundPercent:
    return {" %",
            BacktestTab::tr(
                "Compares the current close with the lowest source low in "
                "the prior N complete CSV/UTC data days, including "
                "extended-hours rows. The current UTC date is excluded; "
                "missing history does not match."),
            BacktestTab::tr("Enter a positive rebound magnitude."), true};
  case ConditionMetric::breakPeriodHigh:
    return {"",
            BacktestTab::tr(
                "Every bar matches only when its close is strictly above the "
                "highest source high in the prior N complete CSV/UTC data "
                "days, including extended-hours rows. The current UTC date "
                "is excluded; missing history does not match."),
            BacktestTab::tr("Equality with the prior high does not match."),
            true};
  case ConditionMetric::breakPeriodLow:
    return {"",
            BacktestTab::tr(
                "Every bar matches only when its close is strictly below the "
                "lowest source low in the prior N complete CSV/UTC data "
                "days, including extended-hours rows. The current UTC date "
                "is excluded; missing history does not match."),
            BacktestTab::tr("Equality with the prior low does not match."),
            true};
  case ConditionMetric::close:
    return {" USD", BacktestTab::tr("Current close price in USD."),
            BacktestTab::tr("Example: 100 means $100 per share."), false};
  case ConditionMetric::sma:
  case ConditionMetric::ema:
  case ConditionMetric::wma:
  case ConditionMetric::bollingerUpper:
  case ConditionMetric::donchianUpper:
  case ConditionMetric::vwap:
    return {" USD", BacktestTab::tr("Indicator price in USD."),
            BacktestTab::tr("Example: 100 means $100 per share."), true};
  case ConditionMetric::macdHistogram:
  case ConditionMetric::momentum:
    return {
        " USD",
        BacktestTab::tr("Signed price difference in USD, not a percentage."),
        BacktestTab::tr("Example: -2 means a $2 negative difference."), true};
  case ConditionMetric::atr:
    return {" USD",
            BacktestTab::tr("Average price range in USD, not a percentage."),
            BacktestTab::tr("Example: 2 means a $2 range."), true};
  case ConditionMetric::trueRange:
    return {" USD",
            BacktestTab::tr("Current bar true range in USD, not a percentage."),
            BacktestTab::tr("Example: 2 means a $2 range."), false};
  case ConditionMetric::rsi:
  case ConditionMetric::adx:
  case ConditionMetric::stochasticPercentK:
    return {" level",
            BacktestTab::tr("Dimensionless oscillator level from 0 to 100, not "
                            "a price change."),
            BacktestTab::tr(
                "Example: 30 means oscillator level 30, not a 30% price drop."),
            true};
  case ConditionMetric::obv:
    return {" shares",
            BacktestTab::tr(
                "Signed cumulative on-balance volume in shares, not dollars."),
            BacktestTab::tr("Example: -100 means net negative 100 shares."),
            false};
  case ConditionMetric::roc:
    return {" %",
            BacktestTab::tr("Signed rate of change over the selected bar "
                            "lookback in percent points."),
            BacktestTab::tr("Example: 5 means a 5% rise, not 0.05%."), true};
  case ConditionMetric::volume:
    return {" shares", BacktestTab::tr("Current bar trading volume in shares."),
            BacktestTab::tr("Example: 100 means 100 shares."), false};
  }
  return {};
}

void updateMetricDisplay(QComboBox *metric, QDoubleSpinBox *threshold,
                         QSpinBox *period, QComboBox *comparison) {
  const auto selectedMetric = metricFrom(metric);
  const auto selectedMetricValue = static_cast<int>(selectedMetric);
  const auto previousMetricValue =
      metric->property("lastConditionMetric").toInt();
  if (previousMetricValue != selectedMetricValue) {
    if (selectedMetric == ConditionMetric::dataDayGainPercent) {
      period->setValue(30);
    } else if (isHistoricalDataDayMetric(selectedMetric)) {
      period->setValue(21);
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
  const bool positiveMagnitude =
      selectedMetric == ConditionMetric::previousDataDayCloseChangePercent ||
      selectedMetric == ConditionMetric::dataDayGainPercent ||
      selectedMetric == ConditionMetric::periodHighDrawdownPercent ||
      selectedMetric == ConditionMetric::periodLowReboundPercent;
  if (isBreakoutMetric(selectedMetric)) {
    threshold->setRange(0.0, 0.0);
    threshold->setValue(0.0);
  } else {
    threshold->setRange(positiveMagnitude ? 0.0001 : -1'000'000'000.0,
                        1'000'000'000.0);
  }
  const bool fixedComparison =
      selectedMetric == ConditionMetric::dataDayGainPercent ||
      selectedMetric == ConditionMetric::periodHighDrawdownPercent ||
      selectedMetric == ConditionMetric::periodLowReboundPercent ||
      isBreakoutMetric(selectedMetric);
  comparison->setEnabled(metric->isEnabled() && !fixedComparison);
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
  } else if (selectedMetric ==
             ConditionMetric::previousDataDayCloseChangePercent) {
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
  } else if (selectedMetric == ConditionMetric::macdHistogram) {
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

strategy::ConditionGroup makeConditionGroup(
    const QComboBox *logic, const QComboBox *metric,
    const QComboBox *comparison, const QDoubleSpinBox *threshold,
    const QSpinBox *period, const QCheckBox *secondEnabled,
    const QComboBox *secondMetric, const QComboBox *secondComparison,
    const QDoubleSpinBox *secondThreshold, const QSpinBox *secondPeriod) {
  auto group = strategy::ConditionGroup{
      .logic = logicFrom(logic),
      .conditions = {makeCondition(metricFrom(metric),
                                   comparisonFrom(comparison),
                                   threshold->value(), period->value())},
  };
  if (secondEnabled->isChecked()) {
    group.conditions.push_back(makeCondition(
        metricFrom(secondMetric), comparisonFrom(secondComparison),
        secondThreshold->value(), secondPeriod->value()));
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
  QString pythonSourceUtf8;
  QString pythonParametersJson;
  BacktestTab::VerificationRunner verificationRunner;
  BacktestTab::ConsentProvider consentProvider;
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
  return bindings::verifyPersistedPythonBacktestConfiguration(
      configuration, storage, workerPaths.resourcesRoot,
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
  return bindings::runPersistedBacktestConfiguration(configuration, storage,
                                                     cancellation);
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
                     QObject::tr("Allow Python Strategy code?"),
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
        controls.run->setEnabled(true);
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
        controls.run->setEnabled(true);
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
          .toStdString()};
  const auto configuredPath = [](const char *name,
                                 const std::filesystem::path &fallback) {
    const auto value = qEnvironmentVariable(name);
    return value.isEmpty() ? fallback
                           : std::filesystem::path{value.toStdString()};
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
  auto applicationPath = std::filesystem::path{
      QCoreApplication::applicationDirPath().toStdString()};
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
  return tab;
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
  setStyleSheet(R"(
    #backtestTab { background: #07111b; color: #dce9f5; }
    QGroupBox { border: 1px solid #28435e; border-radius: 6px; margin-top: 10px; padding-top: 12px; }
    QGroupBox::title { color: #8ed6df; left: 12px; padding: 0 5px; }
    QComboBox, QDateEdit, QDoubleSpinBox, QSpinBox, QLineEdit, QTableWidget { background: #0d1d2c; border: 1px solid #34536e; color: #e8f1f8; padding: 5px; }
    QPushButton { background: #19344a; border: 1px solid #34536e; border-radius: 4px; color: #dce9f5; font-weight: 500; padding: 7px 14px; }
    QPushButton:hover { background: #22455d; }
    QPushButton[actionEmphasis="primary"] { background: #087e8b; border: 1px solid #39b8c2; color: white; font-weight: 700; }
    QPushButton[actionEmphasis="primary"]:hover { background: #0a919f; }
    QPushButton:disabled { background: #17232f; border: 1px solid #263746; color: #708191; }
    QPushButton:disabled:hover { background: #17232f; }
    QLabel[summaryEmphasis="primary"] { color: #f0f7fc; font-size: 16px; font-weight: 700; }
    QLabel[summaryEmphasis="secondary"] { color: #9eb2c5; font-size: 12px; }
    #backtestTradeLogEmptyStateLabel { background: #0d1d2c; border: 1px solid #28435e; border-radius: 6px; color: #9eb2c5; padding: 10px; }
  )");

  auto *root = std::make_unique<QVBoxLayout>(this).release();
  root->setContentsMargins(18, 16, 18, 16);
  root->setSpacing(12);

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
  configuration->setAccessibleName("Backtest run configuration");
  auto *form = std::make_unique<QGridLayout>(configuration).release();

  auto *symbol = std::make_unique<QComboBox>(configuration).release();
  symbol->setObjectName("backtestSymbolCombo");
  symbol->setAccessibleName("Backtest symbol");
  symbol->addItems({"AAPL", "MSFT", "NVDA"});

  auto *strategyCombo = std::make_unique<QComboBox>(configuration).release();
  strategyCombo->setObjectName("backtestStrategyCombo");
  strategyCombo->setAccessibleName("Backtest strategy");
  strategyCombo->addItem(tr("Starter market buy"));
  strategyCombo->addItem(tr("Selectable conditions"));
  strategyCombo->addItem(tr("Python Strategy draft"));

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
  run->setShortcut(QKeySequence{tr("Alt+R")});
  auto *verify =
      std::make_unique<QPushButton>(tr("Verify Reproducibility"), configuration)
          .release();
  verify->setObjectName("backtestVerifyReproducibilityButton");
  verify->setAccessibleName(tr("Verify Python Strategy reproducibility"));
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
  unsavedRuns->setAccessibleName("Unsaved Backtest runs");
  auto *unsavedLayout = std::make_unique<QHBoxLayout>(unsavedRuns).release();
  auto *drafts = std::make_unique<QComboBox>(unsavedRuns).release();
  drafts->setObjectName("backtestUnsavedRunsCombo");
  drafts->setAccessibleName("Unsaved Backtest runs");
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

  auto *tradeLog = std::make_unique<QTableWidget>(0, 5, this).release();
  tradeLog->setObjectName("backtestTradeLogTable");
  tradeLog->setAccessibleName("Backtest fill log");
  tradeLog->setHorizontalHeaderLabels(
      {tr("Time"), tr("Side"), tr("Price"), tr("Shares"), tr("Amount")});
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
  auto *buyMetric = findChild<QComboBox *>("backtestBuyMetricCombo");
  auto *buyComparison = findChild<QComboBox *>("backtestBuyComparisonCombo");
  auto *buyThreshold =
      findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox");
  auto *buyPeriod = findChild<QSpinBox *>("backtestBuyPeriodSpinBox");
  auto *buySecondEnabled =
      findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *buySecondMetric =
      findChild<QComboBox *>("backtestBuySecondMetricCombo");
  auto *buySecondComparison =
      findChild<QComboBox *>("backtestBuySecondComparisonCombo");
  auto *buySecondThreshold =
      findChild<QDoubleSpinBox *>("backtestBuySecondThresholdSpinBox");
  auto *buySecondPeriod =
      findChild<QSpinBox *>("backtestBuySecondPeriodSpinBox");
  auto *sellMetric = findChild<QComboBox *>("backtestSellMetricCombo");
  auto *sellComparison = findChild<QComboBox *>("backtestSellComparisonCombo");
  auto *sellThreshold =
      findChild<QDoubleSpinBox *>("backtestSellThresholdSpinBox");
  auto *sellPeriod = findChild<QSpinBox *>("backtestSellPeriodSpinBox");
  auto *sellSecondEnabled =
      findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox");
  auto *sellSecondMetric =
      findChild<QComboBox *>("backtestSellSecondMetricCombo");
  auto *sellSecondComparison =
      findChild<QComboBox *>("backtestSellSecondComparisonCombo");
  auto *sellSecondThreshold =
      findChild<QDoubleSpinBox *>("backtestSellSecondThresholdSpinBox");
  auto *sellSecondPeriod =
      findChild<QSpinBox *>("backtestSellSecondPeriodSpinBox");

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
  connectMetricDisplay(buyMetric, buyComparison, buyThreshold, buyPeriod);
  connectMetricDisplay(buySecondMetric, buySecondComparison, buySecondThreshold,
                       buySecondPeriod);
  connectMetricDisplay(sellMetric, sellComparison, sellThreshold, sellPeriod);
  connectMetricDisplay(sellSecondMetric, sellSecondComparison,
                       sellSecondThreshold, sellSecondPeriod);
  setSecondConditionEnabled(false, buySecondMetric, buySecondComparison,
                            buySecondThreshold, buySecondPeriod);
  setSecondConditionEnabled(false, sellSecondMetric, sellSecondComparison,
                            sellSecondThreshold, sellSecondPeriod);
  QObject::connect(
      buySecondEnabled, &QCheckBox::toggled, this,
      [setSecondConditionEnabled, buySecondMetric, buySecondComparison,
       buySecondThreshold, buySecondPeriod](const bool enabled) {
        setSecondConditionEnabled(enabled, buySecondMetric, buySecondComparison,
                                  buySecondThreshold, buySecondPeriod);
      });
  QObject::connect(
      sellSecondEnabled, &QCheckBox::toggled, this,
      [setSecondConditionEnabled, sellSecondMetric, sellSecondComparison,
       sellSecondThreshold, sellSecondPeriod](const bool enabled) {
        setSecondConditionEnabled(enabled, sellSecondMetric,
                                  sellSecondComparison, sellSecondThreshold,
                                  sellSecondPeriod);
      });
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
                     static_cast<bool>(runState_->verificationRunner));
  strategyCombo->setEnabled(!operationActive);
  quantity->setEnabled(index != 2);
  quantity->setAccessibleName(index == 2
                                  ? tr("Unused for Python Strategy")
                                  : tr("Starter order quantity in shares"));
}

void BacktestTab::handleBacktestFinished(
    const std::function<void()> &beginDraftRefresh) {
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *status = findChild<QLabel *>("backtestStatusLabel");
  auto *cash = findChild<QLabel *>("backtestCashLabel");
  auto *position = findChild<QLabel *>("backtestPositionLabel");
  auto *market = findChild<QLabel *>("backtestMarketValueLabel");
  auto *equity = findChild<QLabel *>("backtestEquityLabel");
  auto *pnl = findChild<QLabel *>("backtestPnlLabel");
  auto *bars = findChild<QLabel *>("backtestBarsLabel");
  auto *tradeLog = findChild<QTableWidget *>("backtestTradeLogTable");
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

  run->setEnabled(true);
  strategyCombo->setEnabled(true);
  cancel->setEnabled(false);
  setActionEmphasis(*run, QStringLiteral("primary"));
  setActionEmphasis(*cancel, QStringLiteral("secondary"));
  verify->setEnabled(strategyCombo->currentIndex() == 2 &&
                     static_cast<bool>(runState_->verificationRunner));
  const auto result = runState_->watcher.result();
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
    beginDraftRefresh();
    return;
  }

  const auto &snapshot = result.value();
  auto diagnostics = QString{};
  for (const auto &message : snapshot.strategyDiagnostics) {
    if (!diagnostics.isEmpty()) {
      diagnostics.append('\n');
    }
    diagnostics.append(QString::fromStdString(message));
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

  for (const auto &fill : snapshot.fills) {
    const auto milliseconds =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            fill.timestamp.time_since_epoch())
            .count();
    const auto row = tradeLog->rowCount();
    tradeLog->insertRow(row);
    tradeLog->setItem(
        row, 0,
        makeItem(QDateTime::fromMSecsSinceEpoch(milliseconds, QTimeZone::UTC)
                     .toString(Qt::ISODate)));
    tradeLog->setItem(row, 1,
                      makeItem(fill.side == bindings::BacktestFillSide::buy
                                   ? tr("Buy")
                                   : tr("Sell")));
    tradeLog->setItem(row, 2,
                      makeItem(QString{"$%1"}.arg(fill.price, 0, 'f', 4)));
    tradeLog->setItem(row, 3, makeItem(QString::number(fill.quantityShares)));
    tradeLog->setItem(row, 4, makeItem(formatMoney(fill.amount)));
  }
}

std::optional<bindings::PythonStrategyConfiguration>
BacktestTab::currentPythonStrategyDraft() {
  if (runState_->pythonSourceUtf8.isEmpty() ||
      runState_->pythonParametersJson.isEmpty()) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Choose a Python Strategy draft first"));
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
  };
} // GCOVR_EXCL_LINE: the compiler emits no executable instruction here.

void BacktestTab::addSelectableConditions(
    bindings::BacktestConfiguration &configuration) {
  auto *buyLogic = findChild<QComboBox *>("backtestBuyLogicCombo");
  auto *buyMetric = findChild<QComboBox *>("backtestBuyMetricCombo");
  auto *buyComparison = findChild<QComboBox *>("backtestBuyComparisonCombo");
  auto *buyThreshold =
      findChild<QDoubleSpinBox *>("backtestBuyThresholdSpinBox");
  auto *buyPeriod = findChild<QSpinBox *>("backtestBuyPeriodSpinBox");
  auto *buySecondEnabled =
      findChild<QCheckBox *>("backtestBuySecondEnabledCheckBox");
  auto *buySecondMetric =
      findChild<QComboBox *>("backtestBuySecondMetricCombo");
  auto *buySecondComparison =
      findChild<QComboBox *>("backtestBuySecondComparisonCombo");
  auto *buySecondThreshold =
      findChild<QDoubleSpinBox *>("backtestBuySecondThresholdSpinBox");
  auto *buySecondPeriod =
      findChild<QSpinBox *>("backtestBuySecondPeriodSpinBox");
  auto *sellLogic = findChild<QComboBox *>("backtestSellLogicCombo");
  auto *sellMetric = findChild<QComboBox *>("backtestSellMetricCombo");
  auto *sellComparison = findChild<QComboBox *>("backtestSellComparisonCombo");
  auto *sellThreshold =
      findChild<QDoubleSpinBox *>("backtestSellThresholdSpinBox");
  auto *sellPeriod = findChild<QSpinBox *>("backtestSellPeriodSpinBox");
  auto *sellSecondEnabled =
      findChild<QCheckBox *>("backtestSellSecondEnabledCheckBox");
  auto *sellSecondMetric =
      findChild<QComboBox *>("backtestSellSecondMetricCombo");
  auto *sellSecondComparison =
      findChild<QComboBox *>("backtestSellSecondComparisonCombo");
  auto *sellSecondThreshold =
      findChild<QDoubleSpinBox *>("backtestSellSecondThresholdSpinBox");
  auto *sellSecondPeriod =
      findChild<QSpinBox *>("backtestSellSecondPeriodSpinBox");
  configuration.selectableStrategy = strategy::SelectableStrategyPlan{
      .buy = makeConditionGroup(buyLogic, buyMetric, buyComparison,
                                buyThreshold, buyPeriod, buySecondEnabled,
                                buySecondMetric, buySecondComparison,
                                buySecondThreshold, buySecondPeriod),
      .sell = makeConditionGroup(sellLogic, sellMetric, sellComparison,
                                 sellThreshold, sellPeriod, sellSecondEnabled,
                                 sellSecondMetric, sellSecondComparison,
                                 sellSecondThreshold, sellSecondPeriod),
  };
}

void BacktestTab::resetBacktestView() {
  auto *tradeLog = findChild<QTableWidget *>("backtestTradeLogTable");
  tradeLog->setRowCount(0);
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
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  auto pythonStrategy = std::optional<bindings::PythonStrategyConfiguration>{};
  if (strategyCombo->currentIndex() == 2) {
    pythonStrategy = currentPythonStrategyDraft();
    if (!pythonStrategy.has_value()) {
      return;
    }
  }

  resetBacktestView();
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
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  if (strategyCombo->currentIndex() != 2) {
    setLabelText(findChild<QLabel *>("backtestStatusLabel"),
                 tr("Choose a Python Strategy draft first"));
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
  auto *verify =
      findChild<QPushButton *>("backtestVerifyReproducibilityButton");
  auto *run = findChild<QPushButton *>("backtestRunButton");
  auto *cancel = findChild<QPushButton *>("backtestCancelOperationButton");
  auto *status = findChild<QLabel *>("backtestStatusLabel");
  auto *strategyDiagnostics =
      findChild<QPlainTextEdit *>("backtestStrategyDiagnostics");
  auto *diagnosticsBox = findChild<QGroupBox *>("backtestDiagnosticsBox");
  auto *strategyCombo = findChild<QComboBox *>("backtestStrategyCombo");
  run->setEnabled(true);
  strategyCombo->setEnabled(true);
  cancel->setEnabled(false);
  setActionEmphasis(*run, QStringLiteral("primary"));
  setActionEmphasis(*cancel, QStringLiteral("secondary"));
  verify->setEnabled(strategyCombo->currentIndex() == 2 &&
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

void BacktestTab::setPythonStrategyDraft(QString sourceUtf8,
                                         QString canonicalParametersJson) {
  runState_->pythonSourceUtf8 = std::move(sourceUtf8);
  runState_->pythonParametersJson = std::move(canonicalParametersJson);
  if (auto *strategy = findChild<QComboBox *>("backtestStrategyCombo")) {
    strategy->setCurrentIndex(2);
  }
  if (auto *status = findChild<QLabel *>("backtestStatusLabel")) {
    setLabelText(status, tr("Python Strategy draft is ready to run"));
  }
}

void BacktestTab::setVerificationRunner(VerificationRunner runner) {
  runState_->verificationRunner = std::move(runner);
  if (auto *verify =
          findChild<QPushButton *>("backtestVerifyReproducibilityButton")) {
    const auto *strategy = findChild<QComboBox *>("backtestStrategyCombo");
    verify->setEnabled(strategy != nullptr && strategy->currentIndex() == 2 &&
                       static_cast<bool>(runState_->verificationRunner));
  }
}

void BacktestTab::setConsentProvider(ConsentProvider provider) {
  runState_->consentProvider = std::move(provider);
}

} // namespace bte::frontend

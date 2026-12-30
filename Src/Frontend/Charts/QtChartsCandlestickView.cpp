#include "Bte/Frontend/QtChartsCandlestickView.h"

// IWYU pragma: no_include <math>

#include <QBrush>
#include <QCandlestickSeries>
#include <QCandlestickSet>
#include <QChart>
#include <QChartView>
#include <QColor>
#include <QDateTime>
#include <QDateTimeAxis>
#include <QEvent> // IWYU pragma: keep
#include <QFrame>
#include <QGraphicsLayout>
#include <QGraphicsLineItem>
#include <QGraphicsScene>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLegend>
#include <QLegendMarker>
#include <QLineF>
#include <QLineSeries>
#include <QList>
#include <QMargins>
#include <QMouseEvent>
#include <QPainter>
#include <QPen>
#include <QPointF>
#include <QRectF>
#include <QScatterSeries>
#include <QSettings>
#include <QSplitter>
#include <QString>
#include <QTimeZone>
#include <QTimer>
#include <QValueAxis>
#include <QVariant>
#include <QtCharts/qabstractaxis.h>
#include <QtCharts/qabstractseries.h>
#include <QtCore/Qt>
#include <QtGlobal>
#include <QtGui/qimage.h>
#include <QtGui/qpixmap.h>
#include <QtGui/qpolygon.h>

#include <algorithm>
#include <chrono>
#include <cmath> // IWYU pragma: keep
#include <compare>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Bte/Core/Bar.h"

namespace bte::frontend {

class InteractiveChartView final : public QChartView {
public:
  explicit InteractiveChartView(QChart *chart, QtChartsCandlestickView &owner)
      : QChartView(chart, &owner), owner_{owner} {
    setMouseTracking(true);
    setRubberBand(QChartView::NoRubberBand);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    const QPen pen{QColor{137, 165, 190, 160}, 1, Qt::DashLine};
    verticalCrosshair_ = chart->scene()->addLine(QLineF{}, pen);
    horizontalCrosshair_ = chart->scene()->addLine(QLineF{}, pen);
    verticalCrosshair_->setZValue(20);
    horizontalCrosshair_->setZValue(20);
    verticalCrosshair_->hide();
    horizontalCrosshair_->hide();
  }

  void resetWheelGesture() noexcept {
    lastWheelEvent_.reset();
    wheelBurstDelta_ = 0.0;
  }

protected:
  void wheelEvent(QWheelEvent *event) override {
    const auto angleDelta = event->angleDelta().y();
    const auto delta = angleDelta != 0 ? angleDelta : event->pixelDelta().y();
    const auto now = std::chrono::steady_clock::now();
    if (!lastWheelEvent_ || event->phase() == Qt::ScrollBegin ||
        (event->phase() == Qt::NoScrollPhase &&
         now - *lastWheelEvent_ > std::chrono::milliseconds{750})) {
      wheelBurstDelta_ = 0.0;
    }
    lastWheelEvent_ = now;
    const auto nextDelta =
        std::clamp(wheelBurstDelta_ + static_cast<qreal>(delta), -240.0, 240.0);
    const auto appliedDelta = nextDelta - wheelBurstDelta_;
    wheelBurstDelta_ = nextDelta;
    if (appliedDelta != 0.0) {
      const auto plot = chart()->plotArea();
      const auto scene = mapToScene(event->position().toPoint());
      const auto anchor =
          plot.width() > 0.0 ? (scene.x() - plot.left()) / plot.width() : 0.5;
      owner_.zoomAt(std::pow(1.2, appliedDelta / 120.0), anchor);
    }
    if (event->phase() == Qt::ScrollEnd) {
      resetWheelGesture();
    }
    event->accept();
  }

  void mousePressEvent(QMouseEvent *event) override {
    const auto scenePos = mapToScene(event->pos());
    if (event->button() == Qt::LeftButton) {
      const auto protection = owner_.protectionLineAt(scenePos);
      if (protection.has_value()) {
        draggingProtectionIsStopLoss_ = protection;
        emit owner_.protectionDragStarted();
        event->accept();
        return;
      }
    }
    if (event->button() == Qt::LeftButton &&
        chart()->plotArea().contains(scenePos)) {
      panning_ = true;
      lastPanPos_ = event->pos();
      setCursor(Qt::ClosedHandCursor);
      event->accept();
      return;
    }
    QChartView::mousePressEvent(event);
  }

  void mouseMoveEvent(QMouseEvent *event) override {
    if (draggingProtectionIsStopLoss_.has_value()) {
      owner_.updateProtectionPreview(draggingProtectionIsStopLoss_.value(),
                                     mapToScene(event->pos()));
      event->accept();
      return;
    }
    if (panning_) {
      const auto delta = event->pos() - lastPanPos_;
      owner_.panByPixels(-static_cast<double>(delta.x()));
      lastPanPos_ = event->pos();
      event->accept();
      return;
    }

    updateCrosshair(mapToScene(event->pos()));
    QChartView::mouseMoveEvent(event);
  }

  void mouseReleaseEvent(QMouseEvent *event) override {
    if (event->button() == Qt::LeftButton &&
        draggingProtectionIsStopLoss_.has_value()) {
      const auto scenePosition = mapToScene(event->pos());
      const auto isStopLoss = draggingProtectionIsStopLoss_.value();
      draggingProtectionIsStopLoss_.reset();
      if (chart()->plotArea().contains(scenePosition)) {
        const auto price =
            isStopLoss ? owner_.stopLossPrice_ : owner_.takeProfitPrice_;
        if (price.has_value()) {
          emit owner_.protectionPriceDropped(isStopLoss, price.value());
        }
      } else {
        owner_.cancelProtectionPreview();
      }
      event->accept();
      return;
    }
    if (event->button() == Qt::LeftButton && panning_) {
      panning_ = false;
      unsetCursor();
      event->accept();
      return;
    }
    QChartView::mouseReleaseEvent(event);
  }

  void keyPressEvent(QKeyEvent *event) override {
    if (event->key() == Qt::Key_Escape &&
        draggingProtectionIsStopLoss_.has_value()) {
      draggingProtectionIsStopLoss_.reset();
      owner_.cancelProtectionPreview();
      event->accept();
      return;
    }
    QChartView::keyPressEvent(event);
  }

  void leaveEvent(QEvent *event) override {
    verticalCrosshair_->hide();
    horizontalCrosshair_->hide();
    QChartView::leaveEvent(event);
  }

private:
  QtChartsCandlestickView &owner_;
  std::optional<bool> draggingProtectionIsStopLoss_;
  void updateCrosshair(const QPointF &scenePos) {
    const auto plot = chart()->plotArea();
    if (!plot.contains(scenePos)) {
      verticalCrosshair_->hide();
      horizontalCrosshair_->hide();
      return;
    }

    verticalCrosshair_->setLine(scenePos.x(), plot.top(), scenePos.x(),
                                plot.bottom());
    horizontalCrosshair_->setLine(plot.left(), scenePos.y(), plot.right(),
                                  scenePos.y());
    verticalCrosshair_->show();
    horizontalCrosshair_->show();
  }

  QGraphicsLineItem *verticalCrosshair_ = nullptr;
  QGraphicsLineItem *horizontalCrosshair_ = nullptr;
  QPoint lastPanPos_;
  std::optional<std::chrono::steady_clock::time_point> lastWheelEvent_;
  qreal wheelBurstDelta_ = 0.0;
  bool panning_ = false;
};

namespace {

std::size_t blindBarOrdinal(const std::size_t index, const std::size_t start) {
  return index >= start ? index - start + 1U : start - index;
}

qreal toEpochMilliseconds(const core::Timestamp timestamp) {
  return static_cast<qreal>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          timestamp.time_since_epoch())
          .count());
}

constexpr qreal slotIntervalMilliseconds = 60.0 * 60.0 * 1000.0;
constexpr qreal tradeGlyphHalfSize = 8.0;
constexpr qreal tradeGlyphWickClearance = 16.0;
constexpr qreal tradeGlyphCenterOffset =
    tradeGlyphHalfSize + tradeGlyphWickClearance;
constexpr qreal tradeGlyphEdgeReserve =
    tradeGlyphCenterOffset + tradeGlyphHalfSize + 1.0;

qreal toSlotCoordinate(const std::size_t index) {
  return static_cast<qreal>(index) * slotIntervalMilliseconds;
}

QCandlestickSet *makeCandleSet(const core::Bar &bar, const qreal slot) {
  auto owner = std::make_unique<QCandlestickSet>(bar.open, bar.high, bar.low,
                                                 bar.close, slot);
  owner->setProperty("replayUtcTimestamp",
                     static_cast<qint64>(toEpochMilliseconds(bar.ts)));
  return owner.release();
}

QImage makeTradeGlyph(const bool isBuy, const QColor &color) {
  QImage image{16, 16, QImage::Format_ARGB32_Premultiplied};
  image.fill(Qt::transparent);
  QPainter painter{&image};
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(QPen{color, 1.0});
  painter.setBrush(color);
  const auto triangle = isBuy ? QPolygonF{{8.0, 1.0}, {1.0, 14.0}, {15.0, 14.0}}
                              : QPolygonF{{1.0, 1.0}, {15.0, 1.0}, {8.0, 14.0}};
  painter.drawPolygon(triangle);
  return image;
}

void restoreChartPaneSizes(QSplitter &splitter, const QList<int> &sizes) {
  // Equal stretch factors preserve the saved proportions when the splitter
  // receives its final layout size.
  for (int index = 0; index < sizes.size(); ++index) {
    splitter.setStretchFactor(index, 1);
  }
  splitter.setSizes(sizes);
  // The view may not have its final geometry until it is shown.
  auto *target = &splitter;
  QTimer::singleShot(0, target, [target, sizes] { target->setSizes(sizes); });
}

} // namespace

// Owns presentation-only graphics. Series points retain exact financial values;
// glyphs can move in pixel space without altering a fill or its price axis.
class TradeMarkerLayer final : public QObject {
public:
  TradeMarkerLayer(QChart &chart, QDateTimeAxis &axisX, QValueAxis &axisY)
      : chart_{chart} {
    connect(&chart, &QChart::plotAreaChanged, this, [this] { arrange(); });
    connect(
        &axisX, &QDateTimeAxis::rangeChanged, this, [this] { arrange(); },
        Qt::QueuedConnection);
    connect(
        &axisY, &QValueAxis::rangeChanged, this, [this] { arrange(); },
        Qt::QueuedConnection);
  }

  void clear() {
    buyEntryBySlot_.clear();
    entries_.clear();
    reachedBarCount_ = 0;
    visibleFirst_ = 0;
    visibleEnd_ = 0;
  }

  void setReachedBarCount(const std::size_t barCount) {
    reachedBarCount_ = barCount;
    arrange();
  }

  void append(const ChartMarker &marker, const qreal slot,
              const double candleEdgePrice, const QString &displayTime,
              QScatterSeries &series) {
    const auto slotKey = static_cast<qint64>(slot);
    if (marker.isBuy) {
      const auto existing = buyEntryBySlot_.find(slotKey);
      if (existing != buyEntryBySlot_.end()) {
        auto &entry = entries_.at(existing->second);
        ++entry.fillCount;
        entry.glyph->setToolTip(
            entry.firstFillTooltip +
            tr("\n%1 reached Buy fills in this candle; see the trade log for "
               "every fill.")
                .arg(static_cast<qulonglong>(entry.fillCount)));
        return;
      }
    }
    auto glyph = std::make_unique<QGraphicsPixmapItem>(&chart_);
    glyph->setPixmap(QPixmap::fromImage(series.lightMarker()));
    glyph->setData(0, "replayTradeGlyph");
    glyph->setData(1, slot);
    glyph->setZValue(10);
    glyph->hide();
    glyph->setToolTip(tr("%1 fill — %2 — Price: %3")
                          .arg(marker.isBuy ? tr("Buy ▲") : tr("Sell ▼"),
                               displayTime,
                               QString::number(marker.price, 'g', 15)));
    auto leader = std::make_unique<QGraphicsLineItem>(&chart_);
    leader->setPen(QPen{series.color(), 1.0});
    leader->setData(0, "replayTradeLeader");
    leader->setZValue(9);
    leader->hide();
    const auto firstFillTooltip = glyph->toolTip();
    if (marker.isBuy) {
      buyEntryBySlot_.emplace(slotKey, entries_.size());
    }
    entries_.push_back({.point = {slot, candleEdgePrice},
                        .isBuy = marker.isBuy,
                        .series = &series,
                        .firstFillTooltip = firstFillTooltip,
                        .glyph = std::move(glyph),
                        .leader = std::move(leader)});
  }

  void arrange() {
    const auto plot = chart_.plotArea();
    if (plot.width() < 16.0 || plot.height() < 16.0 || reachedBarCount_ == 0 ||
        entries_.empty()) {
      for (auto index = visibleFirst_; index < visibleEnd_; ++index) {
        const auto &entry = entries_.at(index);
        entry.glyph->hide();
        entry.leader->hide();
      }
      visibleFirst_ = 0;
      visibleEnd_ = 0;
      return;
    }

    const auto *axis = qobject_cast<const QDateTimeAxis *>(
        chart_.axes(Qt::Horizontal).front());
    const auto minTime = static_cast<qreal>(axis->min().toMSecsSinceEpoch());
    const auto maxTime = static_cast<qreal>(axis->max().toMSecsSinceEpoch());
    const auto first =
        std::lower_bound(entries_.begin(), entries_.end(), minTime,
                         [](const Entry &entry, const qreal time) {
                           return entry.point.x() < time;
                         });
    const auto lastByAxis =
        std::upper_bound(first, entries_.end(), maxTime,
                         [](const qreal time, const Entry &entry) {
                           return time < entry.point.x();
                         });
    const auto firstUnreached = toSlotCoordinate(reachedBarCount_);
    const auto last =
        std::lower_bound(first, lastByAxis, firstUnreached,
                         [](const Entry &entry, const qreal time) {
                           return entry.point.x() < time;
                         });
    const auto firstIndex = static_cast<std::size_t>(first - entries_.begin());
    const auto endIndex = static_cast<std::size_t>(last - entries_.begin());
    for (auto index = visibleFirst_; index < visibleEnd_; ++index) {
      if (index < firstIndex || index >= endIndex) {
        entries_.at(index).glyph->hide();
        entries_.at(index).leader->hide();
      }
    }

    std::unordered_map<qint64, std::size_t> buyTotals;
    std::unordered_map<qint64, std::size_t> sellTotals;
    for (auto it = first; it != last; ++it) {
      const auto &entry = *it;
      auto &totals = entry.isBuy ? buyTotals : sellTotals;
      ++totals[static_cast<qint64>(entry.point.x())];
    }
    std::unordered_map<qint64, std::size_t> buyOrdinals;
    std::unordered_map<qint64, std::size_t> sellOrdinals;
    const auto capacity = static_cast<std::size_t>(
        std::max(1.0, std::floor((plot.width() - 16.0) / 18.0) + 1.0));
    for (auto it = first; it != last; ++it) {
      const auto &entry = *it;
      const auto key = static_cast<qint64>(entry.point.x());
      auto &totals = entry.isBuy ? buyTotals : sellTotals;
      auto &ordinals = entry.isBuy ? buyOrdinals : sellOrdinals;
      const auto ordinal = ordinals[key]++;
      const auto anchor = chart_.mapToPosition(entry.point, entry.series);
      if (!plot.adjusted(-0.01, -0.01, 0.01, 0.01).contains(anchor)) {
        entry.glyph->hide();
        entry.leader->hide();
        continue;
      }
      const auto columns = std::min(totals[key], capacity);
      const auto row = ordinal / columns;
      const auto width = static_cast<qreal>(columns - 1) * 18.0;
      const auto left =
          std::clamp(anchor.x() - width / 2.0, plot.left() + tradeGlyphHalfSize,
                     plot.right() - tradeGlyphHalfSize - width);
      const auto direction = entry.isBuy ? 1.0 : -1.0;
      const auto minimumCenterY = plot.top() + tradeGlyphHalfSize;
      const auto maximumCenterY = plot.bottom() - tradeGlyphHalfSize;
      auto centerY = anchor.y() + direction * (tradeGlyphCenterOffset +
                                               static_cast<qreal>(row) * 18.0);
      if (centerY < minimumCenterY) {
        centerY = minimumCenterY;
      } else if (centerY > maximumCenterY) {
        centerY = maximumCenterY;
      }
      const QPointF center{left + static_cast<qreal>(ordinal % columns) * 18.0,
                           centerY};
      entry.glyph->setPos(center -
                          QPointF{tradeGlyphHalfSize, tradeGlyphHalfSize});
      entry.glyph->show();
      entry.leader->setLine(QLineF{anchor, center});
      entry.leader->setVisible(totals[key] > 1);
    }
    visibleFirst_ = firstIndex;
    visibleEnd_ = endIndex;
  }

private:
  struct Entry {
    QPointF point;
    bool isBuy = false;
    QScatterSeries *series = nullptr;
    QString firstFillTooltip;
    std::size_t fillCount = 1;
    std::unique_ptr<QGraphicsPixmapItem> glyph;
    std::unique_ptr<QGraphicsLineItem> leader;
  };
  QChart &chart_;
  std::vector<Entry> entries_;
  std::unordered_map<qint64, std::size_t> buyEntryBySlot_;
  std::size_t reachedBarCount_ = 0;
  std::size_t visibleFirst_ = 0;
  std::size_t visibleEnd_ = 0;
};

class VolumeBarLayer final : public QObject {
public:
  VolumeBarLayer(QChart &chart, QLineSeries &series, QDateTimeAxis &axisX,
                 QValueAxis &axisY)
      : chart_{chart}, series_{series} {
    connect(&chart, &QChart::plotAreaChanged, this, [this] { arrange(); });
    connect(
        &axisX, &QDateTimeAxis::rangeChanged, this, [this] { arrange(); },
        Qt::QueuedConnection);
    connect(
        &axisY, &QValueAxis::rangeChanged, this, [this] { arrange(); },
        Qt::QueuedConnection);
  }

  void clear() {
    entries_.clear();
    reachedBarCount_ = 0;
    visibleFirst_ = 0;
    visibleEnd_ = 0;
  }

  void setReachedBarCount(const std::size_t barCount) {
    reachedBarCount_ = std::min(barCount, entries_.size());
    arrange();
  }

  void append(const core::Bar &bar, const qreal slot) {
    auto rectangle = std::make_unique<QGraphicsRectItem>(&chart_);
    const auto rising = bar.close >= bar.open;
    rectangle->setPen(Qt::NoPen);
    rectangle->setBrush(rising ? QColor{42, 178, 121, 190}
                               : QColor{232, 82, 86, 190});
    rectangle->setData(0, "replayVolumeBar");
    rectangle->setData(1, slot);
    rectangle->setToolTip(
        tr("Volume: %1 shares").arg(QString::number(bar.volume, 'f', 0)));
    rectangle->hide();
    entries_.push_back({slot, bar.volume, std::move(rectangle)});
  }

  void arrange() {
    const auto plot = chart_.plotArea();
    if (plot.width() < 16.0 || plot.height() < 16.0 || entries_.empty()) {
      for (auto index = visibleFirst_; index < visibleEnd_; ++index) {
        entries_.at(index).rectangle->hide();
      }
      visibleFirst_ = 0;
      visibleEnd_ = 0;
      return;
    }
    auto *const range = chart_.axes(Qt::Horizontal).front();
    const auto *axis = qobject_cast<const QDateTimeAxis *>(range);
    const auto minTime = static_cast<qreal>(axis->min().toMSecsSinceEpoch());
    const auto maxTime = static_cast<qreal>(axis->max().toMSecsSinceEpoch());
    const auto reachedEnd =
        entries_.begin() + static_cast<std::ptrdiff_t>(reachedBarCount_);
    const auto first = std::lower_bound(
        entries_.begin(), reachedEnd, minTime,
        [](const Entry &entry, const qreal time) { return entry.time < time; });
    const auto last = std::upper_bound(
        first, reachedEnd, maxTime,
        [](const qreal time, const Entry &entry) { return time < entry.time; });
    const auto firstIndex = static_cast<std::size_t>(first - entries_.begin());
    const auto endIndex = static_cast<std::size_t>(last - entries_.begin());
    const auto visibleCount = static_cast<qreal>(last - first);
    const auto width = std::clamp(
        plot.width() / std::max(1.0, visibleCount) * 0.68, 1.0, 12.0);
    for (auto index = visibleFirst_; index < visibleEnd_; ++index) {
      if (index < firstIndex || index >= endIndex) {
        entries_.at(index).rectangle->hide();
      }
    }
    const auto zero = chart_.mapToPosition({minTime, 0.0}, &series_).y();
    for (auto it = first; it != last; ++it) {
      const auto top = chart_.mapToPosition({it->time, it->volume}, &series_);
      it->rectangle->setRect(top.x() - width / 2.0, top.y(), width,
                             std::max(1.0, zero - top.y()));
      it->rectangle->show();
    }
    visibleFirst_ = firstIndex;
    visibleEnd_ = endIndex;
  }

private:
  struct Entry {
    qreal time = 0.0;
    qreal volume = 0.0;
    std::unique_ptr<QGraphicsRectItem> rectangle;
  };
  QChart &chart_;
  QLineSeries &series_;
  std::vector<Entry> entries_;
  std::size_t reachedBarCount_ = 0;
  std::size_t visibleFirst_ = 0;
  std::size_t visibleEnd_ = 0;
};

QtChartsCandlestickView::QtChartsCandlestickView(QWidget *parent)
    : QWidget(parent), chart_(std::make_unique<QChart>().release()),
      volumeChart_(std::make_unique<QChart>().release()),
      chartView_(
          std::make_unique<InteractiveChartView>(chart_, *this).release()),
      volumeChartView_(
          std::make_unique<QChartView>(volumeChart_, this).release()),
      candles_(std::make_unique<QCandlestickSeries>(chart_).release()),
      volume_(std::make_unique<QLineSeries>(volumeChart_).release()),
      stopLossLine_(std::make_unique<QLineSeries>(chart_).release()),
      takeProfitLine_(std::make_unique<QLineSeries>(chart_).release()),
      buyMarkers_(std::make_unique<QScatterSeries>(chart_).release()),
      sellMarkers_(std::make_unique<QScatterSeries>(chart_).release()),
      axisX_(std::make_unique<QDateTimeAxis>(chart_).release()),
      volumeAxisX_(std::make_unique<QDateTimeAxis>(volumeChart_).release()),
      axisY_(std::make_unique<QValueAxis>(chart_).release()),
      volumeAxis_(std::make_unique<QValueAxis>(volumeChart_).release()) {
  setObjectName("replayCandlestickChartView");
  setAccessibleName("K-line candlestick chart");

  candles_->setName(tr("OHLC"));
  candles_->setIncreasingColor(QColor{42, 178, 121});
  candles_->setDecreasingColor(QColor{232, 82, 86});
  candles_->setBodyWidth(0.75);
  candles_->setMaximumColumnWidth(18.0);
  candles_->setMinimumColumnWidth(1.0);
  candles_->setCapsWidth(0.22);
  volume_->setName(tr("Volume"));
  volume_->setColor(QColor{70, 145, 181, 150});
  stopLossLine_->setName(tr("Stop Loss"));
  stopLossLine_->setPen(QPen{QColor{244, 63, 94}, 2.0, Qt::DashLine});
  stopLossLine_->setObjectName("tradingStopLossLine");
  takeProfitLine_->setName(tr("Take Profit"));
  takeProfitLine_->setPen(QPen{QColor{52, 211, 153}, 2.0, Qt::DashLine});
  takeProfitLine_->setObjectName("tradingTakeProfitLine");
  buyMarkers_->setObjectName("replayBuyMarkers");
  buyMarkers_->setName(tr("Buy ▲"));
  buyMarkers_->setColor(QColor{52, 211, 153});
  buyMarkers_->setMarkerShape(QScatterSeries::MarkerShapeTriangle);
  buyMarkers_->setLightMarker(makeTradeGlyph(true, buyMarkers_->color()));
  buyMarkers_->setMarkerSize(16.0);
  sellMarkers_->setObjectName("replaySellMarkers");
  sellMarkers_->setName(tr("Sell ▼"));
  sellMarkers_->setColor(QColor{251, 113, 133});
  sellMarkers_->setMarkerShape(QScatterSeries::MarkerShapeTriangle);
  sellMarkers_->setLightMarker(makeTradeGlyph(false, sellMarkers_->color()));
  sellMarkers_->setMarkerSize(16.0);

  chart_->addSeries(candles_);
  volumeChart_->addSeries(volume_);
  chart_->addSeries(buyMarkers_);
  chart_->addSeries(sellMarkers_);
  chart_->addSeries(stopLossLine_);
  chart_->addSeries(takeProfitLine_);
  chart_->legend()->setVisible(true);
  chart_->legend()->setLabelColor(QColor{198, 220, 239});
  chart_->setBackgroundBrush(QColor{6, 18, 28});
  chart_->setPlotAreaBackgroundBrush(QColor{7, 21, 33});
  chart_->setPlotAreaBackgroundVisible(true);
  chart_->setMargins(QMargins{0, 0, 110, 0});
  chart_->addAxis(axisX_, Qt::AlignBottom);
  chart_->addAxis(axisY_, Qt::AlignLeft);
  volumeChart_->addAxis(volumeAxisX_, Qt::AlignBottom);
  volumeChart_->addAxis(volumeAxis_, Qt::AlignLeft);
  candles_->attachAxis(axisX_);
  candles_->attachAxis(axisY_);
  volume_->attachAxis(volumeAxisX_);
  volume_->attachAxis(volumeAxis_);
  buyMarkers_->attachAxis(axisX_);
  buyMarkers_->attachAxis(axisY_);
  sellMarkers_->attachAxis(axisX_);
  sellMarkers_->attachAxis(axisY_);
  stopLossLine_->attachAxis(axisX_);
  stopLossLine_->attachAxis(axisY_);
  takeProfitLine_->attachAxis(axisX_);
  takeProfitLine_->attachAxis(axisY_);
  stopLossLine_->setVisible(false);
  takeProfitLine_->setVisible(false);

  axisX_->setFormat("yyyy-MM-dd hh:mm");
  volumeAxisX_->setFormat(axisX_->format());
  axisX_->setLabelsVisible(false);
  volumeAxisX_->setLabelsVisible(false);
  volumeAxisX_->setTitleText({});
  axisY_->setLabelFormat("%.2f");
  axisY_->setTitleText(tr("Price (USD)"));
  axisY_->setTitleBrush(QColor{198, 220, 239});
  volumeAxis_->setLabelFormat("%.0f");
  volumeAxis_->setTickCount(3);
  volumeAxis_->setTitleText({});
  axisX_->setGridLineColor(QColor{31, 51, 70});
  axisY_->setGridLineColor(QColor{31, 51, 70});
  axisX_->setLinePenColor(QColor{74, 101, 126});
  axisY_->setLinePenColor(QColor{74, 101, 126});
  axisX_->setLabelsColor(QColor{198, 220, 239});
  axisY_->setLabelsColor(QColor{198, 220, 239});
  volumeAxis_->setLabelsColor(QColor{112, 172, 201});
  volumeAxisX_->setLabelsColor(QColor{198, 220, 239});
  volumeAxisX_->setGridLineColor(QColor{31, 51, 70});
  volumeChart_->legend()->hide();
  volumeChart_->setBackgroundBrush(QColor{6, 18, 28});
  volumeChart_->setPlotAreaBackgroundBrush(QColor{7, 21, 33});
  volumeChart_->setPlotAreaBackgroundVisible(true);
  volumeChart_->setMargins(QMargins{0, 0, 110, 0});
  volume_->hide();
  for (auto *&label : utcTimeLabels_) {
    label = std::make_unique<QGraphicsSimpleTextItem>().release();
    label->setParentItem(volumeChart_);
    label->setData(0, "replayUtcTimeLabel");
    label->setBrush(QColor{198, 220, 239});
    label->setZValue(10.0);
  }
  connect(axisX_, &QDateTimeAxis::rangeChanged, volumeAxisX_,
          [this](const QDateTime &minimum, const QDateTime &maximum) {
            volumeAxisX_->setRange(minimum, maximum);
            const auto first = static_cast<double>(minimum.toMSecsSinceEpoch());
            const auto last = static_cast<double>(maximum.toMSecsSinceEpoch());
            for (const auto &[paneKey, pane] : indicatorPanes_) {
              pane.axisX->setRange(first, last);
              updateIndicatorPaneRange(paneKey);
            }
            arrangeUtcTimeLabels();
          });

  chartView_->setObjectName("replayChartView");
  chartView_->setAccessibleName("K-line chart viewport");
  chartView_->setRenderHint(QPainter::Antialiasing);
  chartView_->setStyleSheet("background-color: #06121d; border: 0;");
  chartView_->setBackgroundBrush(QColor{6, 18, 29});
  chartView_->setFrameShape(QFrame::NoFrame);
  volumeChartView_->setObjectName("replayVolumeChartView");
  volumeChartView_->setAccessibleName("K-line volume viewport (shares)");
  volumeChartView_->setMinimumHeight(96);
  volumeChartView_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  volumeChartView_->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  volumeChartView_->setRenderHint(QPainter::Antialiasing);
  volumeChartView_->setStyleSheet("background-color: #06121d; border: 0;");
  volumeChartView_->setFrameShape(QFrame::NoFrame);

  auto *priceStack = std::make_unique<QWidget>(this).release();
  priceStack->setObjectName("replayPriceChartStack");
  priceStack->setAccessibleName(tr("Replay price chart"));
  auto *priceStackLayout = std::make_unique<QVBoxLayout>(priceStack).release();
  priceStackLayout->setContentsMargins(0, 0, 0, 0);
  priceStackLayout->setSpacing(8);

  summaryLabel_ = std::make_unique<QLabel>(priceStack).release();
  summaryLabel_->setObjectName("replayChartSummaryLabel");
  summaryLabel_->setAccessibleName(tr("Replay chart summary"));
  summaryLabel_->setWordWrap(true);
  summaryLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  summaryLabel_->setStyleSheet("QLabel#replayChartSummaryLabel {"
                               "background-color: #0b1b29; color: #c6dcef;"
                               "border: 1px solid #243b50; border-radius: 8px;"
                               "padding: 8px 12px; font-size: 12px;"
                               "}");
  summaryLabel_->hide();
  priceStackLayout->addWidget(summaryLabel_);

  auto *chartCanvas = std::make_unique<QWidget>(priceStack).release();
  chartCanvas->setObjectName("replayChartCanvas");
  chartCanvas->setAccessibleName(tr("Replay chart canvas"));
  auto *chartCanvasLayout =
      std::make_unique<QGridLayout>(chartCanvas).release();
  chartCanvasLayout->setContentsMargins(0, 0, 0, 0);
  chartCanvasLayout->setSpacing(0);
  chartCanvasLayout->addWidget(chartView_, 0, 0);

  emptyStateMessage_ =
      tr("No candles are loaded.\nShow replay setup to load a preview, or open "
         "a saved Result.");
  emptyStateLabel_ =
      std::make_unique<QLabel>(emptyStateMessage_, chartCanvas).release();
  emptyStateLabel_->setObjectName("replayChartEmptyStateLabel");
  emptyStateLabel_->setAccessibleName(tr("Replay chart status"));
  emptyStateLabel_->setAlignment(Qt::AlignCenter);
  emptyStateLabel_->setWordWrap(true);
  emptyStateLabel_->setAttribute(Qt::WA_TransparentForMouseEvents);
  emptyStateLabel_->setStyleSheet(
      "QLabel#replayChartEmptyStateLabel {"
      "background-color: #06121d; color: #b7c9dc;"
      "border: 1px solid #243b50; border-radius: 10px;"
      "padding: 24px; font-size: 16px;"
      "}");
  chartCanvasLayout->addWidget(emptyStateLabel_, 0, 0);
  priceStackLayout->addWidget(chartCanvas, 1);

  priceStack_ = priceStack;
  chartStackLayout_ = std::make_unique<QVBoxLayout>(this).release();
  chartStackLayout_->setContentsMargins(0, 0, 0, 0);
  chartStackLayout_->setSpacing(0);
  chartStackLayout_->addWidget(priceStack_, 4);
  chartStackLayout_->addWidget(volumeChartView_, 1);

  markerLayer_ = std::make_unique<TradeMarkerLayer>(*chart_, *axisX_, *axisY_);
  volumeBarLayer_ = std::make_unique<VolumeBarLayer>(
      *volumeChart_, *volume_, *volumeAxisX_, *volumeAxis_);
  // Qt can change label margins in the middle of a shared-axis range update.
  // Defer viewport rescaling until all series domains finish that update;
  // synchronous rescaling can reenter Qt's axis/domain notification loop.
  connect(
      chart_, &QChart::plotAreaChanged, this,
      [this] {
        const auto width = std::max(1.0, chart_->plotArea().width());
        const auto height = std::max(1.0, chart_->plotArea().height());
        if (std::fabs(width - lastPlotWidth_) > 0.5 ||
            std::fabs(height - lastPlotHeight_) > 0.5) {
          lastPlotWidth_ = width;
          lastPlotHeight_ = height;
          viewport_.setPlotWidth(width);
          resetAxes();
        }
        alignVolumePlot();
      },
      Qt::QueuedConnection);
  connect(
      volumeChart_, &QChart::plotAreaChanged, this,
      [this] {
        alignVolumePlot();
        arrangeUtcTimeLabels();
      },
      Qt::QueuedConnection);
  // Custom pixel-space glyphs avoid Qt's overlapping scatter rendering. Keep
  // the source points and legends, but do not draw duplicate scatter icons.
  for (auto *series : {buyMarkers_, sellMarkers_}) {
    series->hide();
    for (auto *marker : chart_->legend()->markers(series)) {
      marker->setVisible(true);
    }
  }
  const auto makeFutureDataMask = [](QChart &chart) {
    auto mask = std::make_unique<QGraphicsRectItem>(&chart);
    mask->setData(0, "replayFutureDataMask");
    mask->setZValue(15.0);
    mask->setPen(Qt::NoPen);
    mask->setBrush(QColor{7, 21, 33});
    mask->setAcceptedMouseButtons(Qt::NoButton);
    mask->setAcceptHoverEvents(false);
    mask->hide();
    return mask;
  };
  futureDataMask_ = makeFutureDataMask(*chart_);
  futureVolumeMask_ = makeFutureDataMask(*volumeChart_);
  resetAxes();
  updateAccessibleSummary();
}

QtChartsCandlestickView::~QtChartsCandlestickView() = default;

void QtChartsCandlestickView::setEmptyStateMessage(const QString &message) {
  if (emptyStateMessage_ == message) {
    return;
  }
  emptyStateMessage_ = message;
  updateAccessibleSummary();
}

void QtChartsCandlestickView::setBlindDateMask(
    const bool enabled, const std::size_t startingBarIndex) {
  blindDateMask_ = enabled;
  blindStartingBarIndex_ =
      bars_.empty() ? 0U : std::min(startingBarIndex, bars_.size() - 1U);
  updateAccessibleSummary();
  arrangeUtcTimeLabels();
}

void QtChartsCandlestickView::setProtectionPrices(
    const std::optional<double> stopLoss,
    const std::optional<double> takeProfit) {
  stopLossPrice_ = stopLoss;
  takeProfitPrice_ = takeProfit;
  originalStopLossPrice_ = stopLoss;
  originalTakeProfitPrice_ = takeProfit;
  resetAxes();
}

void QtChartsCandlestickView::setIndicatorSeries(
    std::string seriesId, std::string paneId, const QString &name,
    const std::span<const QPointF> points,
    const std::optional<std::pair<double, double>> fixedRange) {
  removeIndicatorSeries(seriesId);
  QChart *targetChart = chart_;
  QAbstractAxis *targetAxisX = axisX_;
  QValueAxis *targetAxisY = axisY_;
  const auto paneKey = paneId;
  if (paneId != "price") {
    auto pane = indicatorPanes_.find(paneId);
    if (pane == indicatorPanes_.end()) {
      if (chartStackSplitter_ == nullptr) {
        chartStackLayout_->removeWidget(priceStack_);
        chartStackLayout_->removeWidget(volumeChartView_);
        chartStackSplitter_ =
            std::make_unique<QSplitter>(Qt::Vertical, this).release();
        chartStackSplitter_->setObjectName("replayChartPaneSplitter");
        chartStackSplitter_->setHandleWidth(4);
        chartStackSplitter_->setChildrenCollapsible(false);
        chartStackSplitter_->addWidget(priceStack_);
        chartStackSplitter_->addWidget(volumeChartView_);
        chartStackSplitter_->setStretchFactor(0, 4);
        chartStackSplitter_->setStretchFactor(1, 1);
        chartStackSplitter_->setSizes({640, 160});
        connect(chartStackSplitter_, &QSplitter::splitterMoved, this,
                [this](const int, const int) {
                  const auto sizes = chartStackSplitter_->sizes();
                  QSettings settings;
                  for (auto index = 0; index < sizes.size(); ++index) {
                    const auto *widget = chartStackSplitter_->widget(index);
                    settings.setValue(QString{"Trading/ChartPaneSizes/%1"}.arg(
                                          widget->objectName()),
                                      sizes.at(index));
                  }
                });
        chartStackLayout_->addWidget(chartStackSplitter_, 1);
      }
      auto *paneChart = std::make_unique<QChart>().release();
      paneChart->setTitle(QString::fromStdString(paneId));
      paneChart->setTitleBrush(QColor{198, 220, 239});
      paneChart->setBackgroundBrush(QColor{6, 18, 28});
      paneChart->setPlotAreaBackgroundBrush(QColor{7, 21, 33});
      paneChart->setPlotAreaBackgroundVisible(true);
      paneChart->setMargins(QMargins{0, 0, 110, 0});
      paneChart->legend()->hide();
      auto *paneAxisX = std::make_unique<QValueAxis>(paneChart).release();
      auto *paneAxisY = std::make_unique<QValueAxis>(paneChart).release();
      paneAxisX->setLabelsVisible(false);
      paneAxisX->setGridLineColor(QColor{31, 51, 70});
      paneAxisY->setLabelsColor(QColor{198, 220, 239});
      paneAxisY->setGridLineColor(QColor{31, 51, 70});
      paneChart->addAxis(paneAxisX, Qt::AlignBottom);
      paneChart->addAxis(paneAxisY, Qt::AlignLeft);
      auto *paneView = std::make_unique<QChartView>(paneChart, this).release();
      paneView->setObjectName(
          QString{"tradingIndicatorPane%1"}.arg(paneChart->title()));
      paneView->setMinimumHeight(110);
      paneView->setRenderHint(QPainter::Antialiasing);
      paneView->setStyleSheet("background-color: #06121d; border: 0;");
      paneView->setFrameShape(QFrame::NoFrame);
      const auto paneIndex = chartStackSplitter_->indexOf(volumeChartView_);
      chartStackSplitter_->insertWidget(paneIndex, paneView);
      chartStackSplitter_->setStretchFactor(paneIndex, 1);
      const IndicatorPaneState state{.chart = paneChart,
                                     .view = paneView,
                                     .axisX = paneAxisX,
                                     .axisY = paneAxisY,
                                     .fixedRange = fixedRange};
      pane = indicatorPanes_.emplace(std::move(paneId), state).first;
      auto sizes = chartStackSplitter_->sizes();
      const QSettings settings;
      bool hasSavedSize = false;
      for (auto index = 0; index < sizes.size(); ++index) {
        const auto *widget = chartStackSplitter_->widget(index);
        const auto saved = settings.value(
            QString{"Trading/ChartPaneSizes/%1"}.arg(widget->objectName()));
        if (saved.isValid()) {
          sizes[index] = saved.toInt();
          hasSavedSize = true;
        }
      }
      if (hasSavedSize) {
        restoreChartPaneSizes(*chartStackSplitter_, sizes);
      }
      paneAxisX->setRange(
          static_cast<double>(axisX_->min().toMSecsSinceEpoch()),
          static_cast<double>(axisX_->max().toMSecsSinceEpoch()));
    } else if (fixedRange.has_value()) {
      pane->second.fixedRange = fixedRange;
    }
    targetChart = pane->second.chart;
    targetAxisX = pane->second.axisX;
    targetAxisY = pane->second.axisY;
  }
  auto *series = std::make_unique<QLineSeries>(targetChart).release();
  series->setObjectName(QString::fromStdString(seriesId));
  series->setName(name);
  static const std::array<QColor, 8> colors{
      QColor{96, 165, 250}, QColor{251, 191, 36},  QColor{192, 132, 252},
      QColor{52, 211, 153}, QColor{248, 113, 113}, QColor{34, 211, 238},
      QColor{251, 146, 60}, QColor{244, 114, 182}};
  const auto colorIndex = indicatorSeries_.size() % colors.size();
  series->setColor(colors.at(colorIndex));
  series->setPen(QPen{series->color(), 1.6});
  auto values = QList<QPointF>{};
  values.reserve(static_cast<qsizetype>(points.size()));
  for (const auto &point : points) {
    values.append(point);
  }
  series->replace(values);
  targetChart->addSeries(series);
  series->attachAxis(targetAxisX);
  series->attachAxis(targetAxisY);
  indicatorSeries_.emplace(std::move(seriesId),
                           IndicatorSeriesState{.series = series,
                                                .paneId = paneKey == "price"
                                                              ? std::string{}
                                                              : paneKey});
  if (targetChart != chart_) {
    setIndicatorPaneVisible(paneKey, true);
    updateIndicatorPaneRange(paneKey);
  }
}

void QtChartsCandlestickView::appendIndicatorPoint(
    const std::string_view seriesId, const QPointF &point) {
  const auto found = indicatorSeries_.find(std::string{seriesId});
  if (found == indicatorSeries_.end()) {
    return;
  }
  found->second.series->append(point);
  if (!found->second.paneId.empty()) {
    const auto pane = indicatorPanes_.find(found->second.paneId);
    if (pane != indicatorPanes_.end() && !pane->second.fixedRange.has_value() &&
        point.x() >= pane->second.axisX->min() &&
        point.x() <= pane->second.axisX->max()) {
      auto minimum = pane->second.axisY->min();
      auto maximum = pane->second.axisY->max();
      if (point.y() < minimum || point.y() > maximum) {
        const auto padding = std::max(1.0, std::fabs(point.y()) * 0.02);
        pane->second.axisY->setRange(std::min(minimum, point.y() - padding),
                                     std::max(maximum, point.y() + padding));
      }
    }
  }
}

void QtChartsCandlestickView::removeIndicatorSeries(
    const std::string_view seriesId) {
  const auto found = indicatorSeries_.find(std::string{seriesId});
  if (found == indicatorSeries_.end()) {
    return;
  }
  const auto paneId = found->second.paneId;
  auto *parentChart = found->second.series->chart();
  auto removedSeries = std::unique_ptr<QLineSeries>{found->second.series};
  parentChart->removeSeries(removedSeries.get());
  removedSeries.reset();
  indicatorSeries_.erase(found);
  if (!paneId.empty()) {
    const bool hasSeries = std::any_of(
        indicatorSeries_.begin(), indicatorSeries_.end(),
        [&paneId](const auto &entry) { return entry.second.paneId == paneId; });
    if (!hasSeries) {
      const auto pane = indicatorPanes_.find(paneId);
      if (pane != indicatorPanes_.end()) {
        pane->second.view->hide();
        pane->second.view->setParent(nullptr);
        auto removedView = std::unique_ptr<QChartView>{pane->second.view};
        removedView.reset();
        indicatorPanes_.erase(pane);
      }
    } else {
      updateIndicatorPaneRange(paneId);
    }
  }
}

void QtChartsCandlestickView::setIndicatorPaneVisible(
    const std::string_view paneId, const bool visible) {
  const auto pane = indicatorPanes_.find(std::string{paneId});
  if (pane != indicatorPanes_.end()) {
    pane->second.view->setVisible(visible);
  }
}

void QtChartsCandlestickView::updateIndicatorPaneRange(
    const std::string &paneId) {
  const auto pane = indicatorPanes_.find(paneId);
  if (pane == indicatorPanes_.end()) {
    return;
  }
  if (const auto range = pane->second.fixedRange; range.has_value()) {
    pane->second.axisY->setRange(range->first, range->second);
    return;
  }
  const auto minimumX = pane->second.axisX->min();
  const auto maximumX = pane->second.axisX->max();
  auto minimumY = std::numeric_limits<double>::max();
  auto maximumY = std::numeric_limits<double>::lowest();
  for (auto *series : pane->second.chart->series()) {
    const auto *line = qobject_cast<QLineSeries *>(series);
    if (line == nullptr) {
      continue;
    }
    for (const auto &point : line->points()) {
      if (point.x() >= minimumX && point.x() <= maximumX) {
        minimumY = std::min(minimumY, point.y());
        maximumY = std::max(maximumY, point.y());
      }
    }
  }
  if (!std::isfinite(minimumY) || !std::isfinite(maximumY)) {
    return;
  }
  const auto padding = std::max(1.0, (maximumY - minimumY) * 0.08);
  pane->second.axisY->setRange(minimumY - padding, maximumY + padding);
}

std::optional<bool>
QtChartsCandlestickView::protectionLineAt(const QPointF &scenePosition) const {
  if (!chart_->plotArea().contains(scenePosition) ||
      chart_->plotArea().height() <= 0.0) {
    return std::nullopt;
  }
  const auto yForPrice = [this](const double price) {
    const auto range = axisY_->max() - axisY_->min();
    return chart_->plotArea().bottom() -
           (price - axisY_->min()) / range * chart_->plotArea().height();
  };
  const auto stopDistance =
      stopLossPrice_.has_value()
          ? std::fabs(scenePosition.y() - yForPrice(stopLossPrice_.value()))
          : std::numeric_limits<double>::max();
  const auto targetDistance =
      takeProfitPrice_.has_value()
          ? std::fabs(scenePosition.y() - yForPrice(takeProfitPrice_.value()))
          : std::numeric_limits<double>::max();
  if (std::min(stopDistance, targetDistance) > 8.0) {
    return std::nullopt;
  }
  return stopDistance <= targetDistance;
}

void QtChartsCandlestickView::updateProtectionPreview(
    const bool isStopLoss, const QPointF &scenePosition) {
  const auto plot = chart_->plotArea();
  if (!plot.contains(scenePosition) || plot.height() <= 0.0) {
    return;
  }
  const auto fraction =
      std::clamp((plot.bottom() - scenePosition.y()) / plot.height(), 0.0, 1.0);
  const auto rawPrice =
      axisY_->min() + fraction * (axisY_->max() - axisY_->min());
  const auto snappedPrice = std::nearbyint(rawPrice * 100.0) / 100.0;
  if (isStopLoss) {
    stopLossPrice_ = snappedPrice;
  } else {
    takeProfitPrice_ = snappedPrice;
  }
  refreshProtectionSeries();
  for (const auto &[paneId, pane] : indicatorPanes_) {
    static_cast<void>(pane);
    updateIndicatorPaneRange(paneId);
  }
}

void QtChartsCandlestickView::cancelProtectionPreview() {
  stopLossPrice_ = originalStopLossPrice_;
  takeProfitPrice_ = originalTakeProfitPrice_;
  refreshProtectionSeries();
}

void QtChartsCandlestickView::refreshProtectionSeries() {
  const auto minimum = axisX_->min().toMSecsSinceEpoch();
  const auto maximum = axisX_->max().toMSecsSinceEpoch();
  const auto update = [minimum, maximum](QLineSeries &series,
                                         const std::optional<double> price) {
    if (!price.has_value()) {
      series.clear();
      series.setVisible(false);
      return;
    }
    series.replace({QPointF{static_cast<qreal>(minimum), price.value()},
                    QPointF{static_cast<qreal>(maximum), price.value()}});
    series.setVisible(true);
  };
  update(*stopLossLine_, stopLossPrice_);
  update(*takeProfitLine_, takeProfitPrice_);
}

void QtChartsCandlestickView::updateAccessibleSummary() {
  const auto reachedEnd = toSlotCoordinate(presentedBarCount_);
  const auto reachedCount = [reachedEnd](const std::vector<QPointF> &points) {
    return static_cast<std::size_t>(
        std::lower_bound(points.begin(), points.end(), reachedEnd,
                         [](const QPointF &point, const qreal slot) {
                           return point.x() < slot;
                         }) -
        points.begin());
  };
  buyFillCount_ = reachedCount(cachedBuyMarkerPoints_);
  sellFillCount_ = reachedCount(cachedSellMarkerPoints_);
  QString description;
  volumeChartView_->setVisible(!bars_.empty());
  if (presentedBarCount_ == 0) {
    description = emptyStateMessage_;
    emptyStateLabel_->setText(description);
    emptyStateLabel_->setAccessibleDescription(description);
    emptyStateLabel_->setVisible(true);
  } else {
    emptyStateLabel_->setVisible(false);
    const auto &bar = bars_.at(presentedBarCount_ - 1);
    const auto timestamp = [&] {
      if (blindDateMask_) {
        const auto origin = std::chrono::floor<std::chrono::days>(
            bars_.at(blindStartingBarIndex_).ts);
        const auto current = std::chrono::floor<std::chrono::days>(bar.ts);
        const auto relativeDay = (current - origin).count();
        return tr("Day %1, bar %2")
            .arg(relativeDay)
            .arg(static_cast<qulonglong>(blindBarOrdinal(
                presentedBarCount_ - 1U, blindStartingBarIndex_)));
      }
      return QDateTime::fromMSecsSinceEpoch(
                 static_cast<qint64>(toEpochMilliseconds(bar.ts)),
                 QTimeZone::UTC)
          .toString("yyyy-MM-dd HH:mm 'UTC'");
    }();
    const auto fillDescription = [this] {
      if (buyFillCount_ == 0U && sellFillCount_ == 0U) {
        return tr("Reached bars contain no buy or sell fills.");
      }
      return tr("Reached bars contain %1 buy fill%2 and %3 sell fill%4.")
          .arg(static_cast<qulonglong>(buyFillCount_))
          .arg(buyFillCount_ == 1U ? "" : "s")
          .arg(static_cast<qulonglong>(sellFillCount_))
          .arg(sellFillCount_ == 1U ? "" : "s");
    }();
    description =
        tr("Latest reached bar: %1. Open %2 USD, high %3 USD, low %4 USD, "
           "close %5 USD, volume %6 shares. The chart contains %7 reached "
           "bars. %8")
            .arg(timestamp)
            .arg(QString::number(bar.open, 'f', 2))
            .arg(QString::number(bar.high, 'f', 2))
            .arg(QString::number(bar.low, 'f', 2))
            .arg(QString::number(bar.close, 'f', 2))
            .arg(QString::number(bar.volume, 'f', 0))
            .arg(static_cast<qulonglong>(presentedBarCount_))
            .arg(fillDescription);
  }
  summaryLabel_->setText(description);
  summaryLabel_->setAccessibleDescription(description);
  summaryLabel_->setVisible(presentedBarCount_ != 0);
  setAccessibleDescription(description);
  chartView_->setAccessibleDescription(description);
}

void QtChartsCandlestickView::setBarWindow(
    const std::span<const core::Bar> visible) {
  std::vector<std::string> indicatorIds;
  indicatorIds.reserve(indicatorSeries_.size());
  for (const auto &[seriesId, state] : indicatorSeries_) {
    static_cast<void>(state);
    indicatorIds.push_back(seriesId);
  }
  for (const auto &seriesId : indicatorIds) {
    removeIndicatorSeries(seriesId);
  }
  chartView_->resetWheelGesture();
  clearMarkers();
  candles_->clear();
  volume_->clear();
  volumeBarLayer_->clear();
  bars_.clear();
  presentedBarCount_ = 0;
  renderedFirstBar_ = 0;
  renderedEndBar_ = 0;
  cachedBuyMarkerPoints_.clear();
  cachedSellMarkerPoints_.clear();
  slotByTimestamp_.clear();
  viewport_.reset();
  viewport_.setReachedCount(0);
  reservedLabelWidth_ = 0.0;
  appendBars(visible);
  chart_->setMargins(QMargins{0, 0, 110, 0});
  volumeChart_->setMargins(QMargins{0, 0, 110, 0});
  chart_->layout()->activate();
  volumeChart_->layout()->activate();
}

void QtChartsCandlestickView::setReachedBarCount(const std::size_t barCount) {
  const auto reachedBarCount = std::min(barCount, bars_.size());
  if (reachedBarCount == presentedBarCount_) {
    return;
  }

  if (reachedBarCount < presentedBarCount_) {
    chartView_->resetWheelGesture();
    viewport_.reset();
  }
  presentedBarCount_ = reachedBarCount;
  viewport_.setReachedCount(presentedBarCount_);
  markerLayer_->setReachedBarCount(presentedBarCount_);
  volumeBarLayer_->setReachedBarCount(presentedBarCount_);
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(viewport_.isFollowingLatest());
}

void QtChartsCandlestickView::appendBar(const core::Bar &bar) {
  appendBars(std::span<const core::Bar>{&bar, 1});
}

void QtChartsCandlestickView::appendBars(
    const std::span<const core::Bar> bars) {
  std::vector<core::Bar> validBars;
  validBars.reserve(bars.size());
  for (const auto &bar : bars) {
    if (bar.isValid()) {
      validBars.push_back(bar);
    }
  }
  for (const auto &bar : validBars) {
    const auto slot = toSlotCoordinate(bars_.size());
    slotByTimestamp_.emplace(
        static_cast<std::int64_t>(toEpochMilliseconds(bar.ts)), slot);
    bars_.push_back(bar);
    volumeBarLayer_->append(bar, slot);
  }
  presentedBarCount_ = bars_.size();
  viewport_.setPlotWidth(chart_->plotArea().width());
  viewport_.setReachedCount(presentedBarCount_);
  markerLayer_->setReachedBarCount(presentedBarCount_);
  volumeBarLayer_->setReachedBarCount(presentedBarCount_);
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(viewport_.isFollowingLatest());
}

void QtChartsCandlestickView::arrangeUtcTimeLabels() {
  const auto plot = volumeChart_->plotArea();
  const auto visible = viewport_.visibleSlots();
  if (plot.width() < 16.0 || plot.height() < 16.0 ||
      visible.first == visible.end) {
    for (auto *label : utcTimeLabels_) {
      label->hide();
    }
    return;
  }
  const auto labelCount = static_cast<int>(std::min<std::size_t>(
      visible.end - visible.first, plot.width() >= 900.0 ? 5 : 3));
  axisX_->setTickCount(std::max(3, labelCount));
  volumeAxisX_->setTickCount(axisX_->tickCount());
  const auto format =
      dailyTimeframe_ ? QString{"yyyy-MM-dd"} : QString{"yyyy-MM-dd hh:mm"};
  qreal previousLabelRight = -std::numeric_limits<qreal>::infinity();
  for (auto index = 0; index < static_cast<int>(utcTimeLabels_.size());
       ++index) {
    auto *label = utcTimeLabels_.at(static_cast<std::size_t>(index));
    if (index >= labelCount) {
      label->hide();
      continue;
    }
    const auto slot =
        visible.first + (labelCount == 1
                             ? 0
                             : (visible.end - visible.first - 1) *
                                   static_cast<std::size_t>(index) /
                                   static_cast<std::size_t>(labelCount - 1));
    if (blindDateMask_) {
      const auto origin = std::chrono::floor<std::chrono::days>(
          bars_.at(blindStartingBarIndex_).ts);
      const auto relativeDay =
          (std::chrono::floor<std::chrono::days>(bars_.at(slot).ts) - origin)
              .count();
      label->setText(tr("Day %1").arg(relativeDay));
    } else {
      label->setText(
          QDateTime::fromMSecsSinceEpoch(
              static_cast<qint64>(toEpochMilliseconds(bars_.at(slot).ts)),
              QTimeZone::UTC)
              .toString(format) +
          " UTC");
    }
    const auto center =
        volumeChart_->mapToPosition({toSlotCoordinate(slot), 0.0}, volume_).x();
    const auto textWidth = label->boundingRect().width();
    const auto left = std::clamp(center - textWidth / 2.0, plot.left(),
                                 plot.right() - textWidth);
    if (left < previousLabelRight + 8.0) {
      label->hide();
      continue;
    }
    label->setPos(left, plot.bottom() + 5.0);
    label->show();
    previousLabelRight = left + textWidth;
  }
}

void QtChartsCandlestickView::setMarkers(
    const std::span<const ChartMarker> markers) {
  clearMarkers();
  appendMarkers(markers);
}

void QtChartsCandlestickView::appendMarkers(
    const std::span<const ChartMarker> markers) {
  for (const auto &marker : markers) {
    const auto candleTimestamp = static_cast<qint64>(
        toEpochMilliseconds(marker.candleTimestamp.value_or(marker.timestamp)));
    const auto slot = slotByTimestamp_.find(candleTimestamp);
    if (!std::isfinite(marker.price) || marker.price <= 0.0 ||
        slot == slotByTimestamp_.end()) {
      continue;
    }
    const auto barIndex =
        static_cast<std::size_t>(slot->second / slotIntervalMilliseconds);
    const auto &bar = bars_.at(barIndex);
    const auto displayTime = [&] {
      if (blindDateMask_) {
        const auto origin = std::chrono::floor<std::chrono::days>(
            bars_.at(blindStartingBarIndex_).ts);
        const auto current = std::chrono::floor<std::chrono::days>(bar.ts);
        const auto relativeDay = (current - origin).count();
        const auto relativeBar =
            blindBarOrdinal(barIndex, blindStartingBarIndex_);
        return tr("Day %1 · Bar %2")
            .arg(relativeDay)
            .arg(static_cast<qulonglong>(relativeBar));
      }
      return QDateTime::fromMSecsSinceEpoch(
                 static_cast<qint64>(toEpochMilliseconds(marker.timestamp)),
                 QTimeZone::UTC)
          .toString(Qt::ISODate);
    }();
    auto *series = marker.isBuy ? buyMarkers_ : sellMarkers_;
    auto &cachedPoints =
        marker.isBuy ? cachedBuyMarkerPoints_ : cachedSellMarkerPoints_;
    cachedPoints.emplace_back(slot->second, marker.price);
    markerLayer_->append(marker, slot->second,
                         marker.isBuy ? bar.low : bar.high, displayTime,
                         *series);
  }
  updatePresentedMarkerSeries();
  markerLayer_->arrange();
  updateAccessibleSummary();
}

void QtChartsCandlestickView::clearMarkers() {
  buyFillCount_ = 0;
  sellFillCount_ = 0;
  markerLayer_->clear();
  markerLayer_->setReachedBarCount(presentedBarCount_);
  cachedBuyMarkerPoints_.clear();
  cachedSellMarkerPoints_.clear();
  buyMarkers_->clear();
  sellMarkers_->clear();
  updateAccessibleSummary();
}

std::size_t QtChartsCandlestickView::candleCount() const noexcept {
  return presentedBarCount_;
}

std::size_t QtChartsCandlestickView::volumePointCount() const noexcept {
  return presentedBarCount_;
}

std::size_t QtChartsCandlestickView::markerCount() const noexcept {
  const auto reachedEnd = toSlotCoordinate(presentedBarCount_);
  const auto reachedCount = [reachedEnd](const std::vector<QPointF> &points) {
    return static_cast<std::size_t>(
        std::lower_bound(points.begin(), points.end(), reachedEnd,
                         [](const QPointF &point, const qreal slot) {
                           return point.x() < slot;
                         }) -
        points.begin());
  };
  return reachedCount(cachedBuyMarkerPoints_) +
         reachedCount(cachedSellMarkerPoints_);
}

ReplayVisibleSlots QtChartsCandlestickView::visibleSlots() const {
  return viewport_.visibleSlots();
}

bool QtChartsCandlestickView::isFollowingLatest() const {
  return viewport_.isFollowingLatest();
}

bool QtChartsCandlestickView::canFitReachedBars() const {
  return viewport_.canFitReachedBars();
}

bool QtChartsCandlestickView::fitReachedBars() {
  if (!viewport_.fitReachedBars()) {
    return false;
  }
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(true);
  return true;
}

void QtChartsCandlestickView::followLatest() {
  viewport_.followLatest();
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(true);
}

void QtChartsCandlestickView::zoomAt(const double factor,
                                     const double anchorFraction) {
  viewport_.zoom(factor, anchorFraction);
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(viewport_.isFollowingLatest());
}

void QtChartsCandlestickView::panByPixels(const double pixelDelta) {
  viewport_.pan(pixelDelta / viewport_.slotWidth());
  resetAxes();
  arrangeUtcTimeLabels();
  emit viewportModeChanged(false);
}

void QtChartsCandlestickView::zoomIn() { zoomAt(1.2, 0.5); }

void QtChartsCandlestickView::zoomOut() { zoomAt(1.0 / 1.2, 0.5); }

void QtChartsCandlestickView::resetZoom() {
  chartView_->resetWheelGesture();
  viewport_.reset();
  resetAxes();
  emit viewportModeChanged(true);
}

void QtChartsCandlestickView::setDailyTimeframe(const bool daily) {
  if (dailyTimeframe_ == daily) {
    return;
  }
  dailyTimeframe_ = daily;
  reservedLabelWidth_ = 0.0;
  chart_->setMargins(QMargins{0, 0, 110, 0});
  volumeChart_->setMargins(QMargins{0, 0, 110, 0});
  axisX_->setFormat(daily ? "yyyy-MM-dd" : "yyyy-MM-dd hh:mm");
  volumeAxisX_->setFormat(axisX_->format());
  resetAxes();
  chart_->layout()->activate();
  volumeChart_->layout()->activate();
}

void QtChartsCandlestickView::resetAxes() {
  updateAccessibleSummary();
  updateVisibleSeries();
  candles_->setMaximumColumnWidth(viewport_.slotWidth() * 0.75);
  if (presentedBarCount_ == 0) {
    const auto now = QDateTime::currentDateTimeUtc();
    axisX_->setRange(now.addDays(-1), now);
    axisY_->setRange(0.0, 1.0);
    volumeAxis_->setRange(0.0, 1.0);
  } else {
    const auto visible = viewport_.visibleSlots();
    const auto minTimestamp = viewport_.firstSlot() * slotIntervalMilliseconds;
    const auto maxTimestamp =
        (viewport_.firstSlot() + viewport_.slotCapacity()) *
        slotIntervalMilliseconds;
    qreal minPrice = std::numeric_limits<qreal>::max();
    qreal maxPrice = std::numeric_limits<qreal>::lowest();
    qreal maxVolume = 0.0;

    for (auto index = visible.first; index < visible.end; ++index) {
      const auto &bar = bars_.at(index);
      minPrice = std::min(minPrice, bar.low);
      maxPrice = std::max(maxPrice, bar.high);
      maxVolume = std::max(maxVolume, bar.volume);
    }

    const auto includeProtection = [&](const std::optional<double> price) {
      if (price.has_value() && std::isfinite(*price) && *price > 0.0) {
        minPrice = std::min(minPrice, *price);
        maxPrice = std::max(maxPrice, *price);
      }
    };
    includeProtection(stopLossPrice_);
    includeProtection(takeProfitPrice_);

    // Reserve the glyph, its wick gap, and one pixel for rounding. Only visible
    // candle and protective prices determine this display range, never fills.
    const auto priceSpan = maxPrice - minPrice;
    const auto maximumPixelPadding = priceSpan * 0.5;
    const auto availablePixelHeight = std::max(
        50.0, chart_->plotArea().height() - 2.0 * tradeGlyphEdgeReserve);
    auto pixelPadding = maximumPixelPadding;
    const auto pixelPaddingForClearance =
        priceSpan * tradeGlyphEdgeReserve / availablePixelHeight;
    if (pixelPaddingForClearance < pixelPadding) {
      pixelPadding = pixelPaddingForClearance;
    }
    const auto padding = std::max({priceSpan * 0.08, 1.0, pixelPadding});
    axisX_->setRange(QDateTime::fromMSecsSinceEpoch(
                         static_cast<qint64>(minTimestamp), QTimeZone::UTC),
                     QDateTime::fromMSecsSinceEpoch(
                         static_cast<qint64>(maxTimestamp), QTimeZone::UTC));
    axisY_->setRange(minPrice - padding, maxPrice + padding);
    volumeAxis_->setRange(0.0, std::max(1.0, maxVolume * 1.08));
  }
  axisX_->setTickCount(presentedBarCount_ < 3 ? 3 : 5);
  volumeAxisX_->setTickCount(axisX_->tickCount());
  volumeBarLayer_->arrange();
  markerLayer_->arrange();
  updateFutureDataMasks();
  refreshProtectionSeries();
}

void QtChartsCandlestickView::updatePresentedMarkerSeries() {
  const auto visible = viewport_.visibleSlots();
  const auto firstVisibleSlot = toSlotCoordinate(visible.first);
  const auto endVisibleSlot = toSlotCoordinate(visible.end);
  const auto replaceVisiblePoints =
      [firstVisibleSlot, endVisibleSlot](
          const std::vector<QPointF> &cachedPoints, QScatterSeries &series) {
        const auto first = std::lower_bound(
            cachedPoints.begin(), cachedPoints.end(), firstVisibleSlot,
            [](const QPointF &point, const qreal slot) {
              return point.x() < slot;
            });
        const auto end =
            std::lower_bound(first, cachedPoints.end(), endVisibleSlot,
                             [](const QPointF &point, const qreal slot) {
                               return point.x() < slot;
                             });
        auto points = QList<QPointF>{};
        points.reserve(static_cast<qsizetype>(end - first));
        for (auto it = first; it != end; ++it) {
          points.append(*it);
        }
        if (series.points() != points) {
          series.replace(points);
        }
      };
  replaceVisiblePoints(cachedBuyMarkerPoints_, *buyMarkers_);
  replaceVisiblePoints(cachedSellMarkerPoints_, *sellMarkers_);
}

void QtChartsCandlestickView::updateVisibleSeries() {
  const auto visible = viewport_.visibleSlots();
  const auto first = visible.first;
  const auto end = std::min(visible.end, presentedBarCount_);
  if (first == renderedFirstBar_ && end == renderedEndBar_ &&
      candles_->count() == static_cast<qsizetype>(end - first) &&
      volume_->count() == static_cast<qsizetype>(end - first)) {
    updatePresentedMarkerSeries();
    return;
  }

  auto candleSets = QList<QCandlestickSet *>{};
  auto candleOwners = std::vector<std::unique_ptr<QCandlestickSet>>{};
  candleSets.reserve(static_cast<qsizetype>(end - first));
  candleOwners.reserve(end - first);
  auto volumePoints = QList<QPointF>{};
  volumePoints.reserve(static_cast<qsizetype>(end - first));
  for (auto index = first; index < end; ++index) {
    const auto slot = toSlotCoordinate(index);
    candleOwners.emplace_back(makeCandleSet(bars_.at(index), slot));
    candleSets.append(candleOwners.back().get());
    volumePoints.append({slot, bars_.at(index).volume});
  }

  candles_->clear();
  if (!candleSets.isEmpty() && !candles_->append(candleSets)) {
    return;
  }
  for (auto &owner : candleOwners) {
    [[maybe_unused]] auto *qtOwnedCandle = owner.release();
  }
  volume_->replace(volumePoints);
  renderedFirstBar_ = first;
  renderedEndBar_ = end;
  updatePresentedMarkerSeries();
}

void QtChartsCandlestickView::updateFutureDataMasks() {
  const auto hasUnreachedBars = presentedBarCount_ < bars_.size();
  const auto updateMask = [this, hasUnreachedBars](
                              QChart &chart, QAbstractSeries &series,
                              QValueAxis &axisY, QGraphicsRectItem &mask) {
    const auto plot = chart.plotArea();
    if (!hasUnreachedBars || plot.width() < 1.0 || plot.height() < 1.0) {
      mask.hide();
      return;
    }
    if (presentedBarCount_ == 0) {
      mask.setRect(plot);
      mask.show();
      return;
    }
    const auto firstUnreachedSlot = toSlotCoordinate(presentedBarCount_);
    const auto position =
        chart.mapToPosition({firstUnreachedSlot, axisY.min()}, &series);
    if (!std::isfinite(position.x())) {
      mask.hide();
      return;
    }
    const auto left = std::clamp(position.x(), plot.left(), plot.right());
    if (plot.right() - left < 1.0) {
      mask.hide();
      return;
    }
    mask.setRect(QRectF{left, plot.top(), plot.right() - left, plot.height()});
    mask.show();
  };
  updateMask(*chart_, *candles_, *axisY_, *futureDataMask_);
  updateMask(*volumeChart_, *volume_, *volumeAxis_, *futureVolumeMask_);
}

void QtChartsCandlestickView::alignVolumePlot() {
  chart_->layout()->activate();
  volumeChart_->layout()->activate();
  const auto pricePlot = chart_->plotArea();
  const auto volumePlot = volumeChart_->plotArea();
  if (pricePlot.width() < 16.0 || volumePlot.height() < 16.0) {
    return;
  }
  // QChart::setPlotArea moves series domains, but Qt's axes still use the
  // automatic layout rectangle. Align through margins so candles, custom
  // volume columns AND rendered time grids share the same geometry.
  auto priceMargins = chart_->margins();
  auto volumeMargins = volumeChart_->margins();
  const auto priceLabelWidth = pricePlot.left() - priceMargins.left();
  const auto volumeLabelWidth = volumePlot.left() - volumeMargins.left();
  // Retain intrinsic label space, not the compensated plot position: the
  // latter feeds rounded margins back into the next update and accumulates
  // blank space as labels change. Retention prevents a large-volume edge bar
  // from repeatedly leaving and reentering the viewport as its labels resize.
  reservedLabelWidth_ =
      std::max({reservedLabelWidth_, priceLabelWidth, volumeLabelWidth});
  priceMargins.setLeft(
      static_cast<int>(std::round(reservedLabelWidth_ - priceLabelWidth)));
  volumeMargins.setLeft(
      static_cast<int>(std::round(reservedLabelWidth_ - volumeLabelWidth)));
  if (chart_->margins() != priceMargins) {
    chart_->setMargins(priceMargins);
  }
  if (volumeChart_->margins() != volumeMargins) {
    volumeChart_->setMargins(volumeMargins);
  }
}

} // namespace bte::frontend

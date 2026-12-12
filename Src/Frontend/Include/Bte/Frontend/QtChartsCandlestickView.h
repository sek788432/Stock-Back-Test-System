#pragma once

#include "Bte/Core/Bar.h" // IWYU pragma: keep
#include "Bte/Frontend/IChartView.h"
#include "Bte/Frontend/ReplayBarViewport.h"

#include <QObject>
#include <QPointF>
#include <QString>
#include <QWidget>

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span> // IWYU pragma: keep
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class QChart;
class QChartView;
class QCandlestickSeries;
class QDateTimeAxis;
class QGraphicsRectItem;
class QGraphicsSimpleTextItem;
class QLineSeries;
class QLabel;
class QScatterSeries;
class QSplitter;
class QValueAxis;
class QVBoxLayout;
class QWidget;

namespace bte::frontend {

class TradeMarkerLayer;
class VolumeBarLayer;
class InteractiveChartView;

class QtChartsCandlestickView final : public QWidget, public IChartView {
  Q_OBJECT

public:
  explicit QtChartsCandlestickView(QWidget *parent = nullptr);
  ~QtChartsCandlestickView() override;
  QtChartsCandlestickView(const QtChartsCandlestickView &) = delete;
  QtChartsCandlestickView &operator=(const QtChartsCandlestickView &) = delete;
  QtChartsCandlestickView(QtChartsCandlestickView &&) = delete;
  QtChartsCandlestickView &operator=(QtChartsCandlestickView &&) = delete;

  void setBarWindow(std::span<const core::Bar> visible) override;
  void setReachedBarCount(std::size_t barCount) override;
  void appendBar(const core::Bar &bar) override;
  void appendBars(std::span<const core::Bar> bars) override;
  void setMarkers(std::span<const ChartMarker> markers) override;
  void appendMarkers(std::span<const ChartMarker> markers) override;
  void clearMarkers() override;
  void setEmptyStateMessage(const QString &message);
  void setBlindDateMask(bool enabled, std::size_t startingBarIndex = 0);
  void setProtectionPrices(std::optional<double> stopLoss,
                           std::optional<double> takeProfit);
  void setIndicatorSeries(std::string seriesId, std::string paneId,
                          const QString &name,
                          std::span<const QPointF> points,
                          std::optional<std::pair<double, double>> fixedRange =
                              std::nullopt);
  void appendIndicatorPoint(std::string_view seriesId, const QPointF &point);
  void removeIndicatorSeries(std::string_view seriesId);

  [[nodiscard]] std::size_t candleCount() const noexcept;
  [[nodiscard]] std::size_t volumePointCount() const noexcept;
  [[nodiscard]] std::size_t markerCount() const noexcept;
  [[nodiscard]] ReplayVisibleSlots visibleSlots() const;
  [[nodiscard]] bool isFollowingLatest() const;
  [[nodiscard]] bool canFitReachedBars() const;
  [[nodiscard]] bool fitReachedBars();
  void followLatest();

  void zoomIn();
  void zoomOut();
  void resetZoom();
  void setDailyTimeframe(bool daily);

signals:
  void viewportModeChanged(bool followingLatest);
  void protectionDragStarted();
  void protectionPriceDropped(bool isStopLoss, double price);

private:
  friend class InteractiveChartView;
  struct IndexedMarker final {
    ChartMarker marker;
    std::size_t barIndex = 0;
  };

  void updateAccessibleSummary();
  void zoomAt(double factor, double anchorFraction);
  void panByPixels(double pixelDelta);
  void resetAxes();
  void updateVisibleSeries();
  void updateFutureDataMasks();
  void updatePresentedMarkerSeries();
  [[nodiscard]] std::optional<bool>
  protectionLineAt(const QPointF &scenePosition) const;
  void updateProtectionPreview(bool isStopLoss, const QPointF &scenePosition);
  void cancelProtectionPreview();
  void refreshProtectionSeries();
  void updateIndicatorPaneRange(std::string_view paneId);
  void setIndicatorPaneVisible(std::string_view paneId, bool visible);
  void alignVolumePlot();
  void arrangeUtcTimeLabels();

  QChart *chart_ = nullptr;
  QChart *volumeChart_ = nullptr;
  InteractiveChartView *chartView_;
  QChartView *volumeChartView_ = nullptr;
  QLabel *summaryLabel_ = nullptr;
  QLabel *emptyStateLabel_ = nullptr;
  QCandlestickSeries *candles_ = nullptr;
  QLineSeries *volume_ = nullptr;
  QLineSeries *stopLossLine_ = nullptr;
  QLineSeries *takeProfitLine_ = nullptr;
  QScatterSeries *buyMarkers_ = nullptr;
  QScatterSeries *sellMarkers_ = nullptr;
  QDateTimeAxis *axisX_ = nullptr;
  QDateTimeAxis *volumeAxisX_ = nullptr;
  QValueAxis *axisY_ = nullptr;
  QValueAxis *volumeAxis_ = nullptr;
  std::unique_ptr<TradeMarkerLayer> markerLayer_;
  std::unique_ptr<VolumeBarLayer> volumeBarLayer_;
  std::unique_ptr<QGraphicsRectItem> futureDataMask_;
  std::unique_ptr<QGraphicsRectItem> futureVolumeMask_;
  std::array<QGraphicsSimpleTextItem *, 5> utcTimeLabels_{};
  bool dailyTimeframe_ = false;
  bool blindDateMask_ = false;
  std::size_t blindStartingBarIndex_ = 0;
  ReplayBarViewport viewport_;
  double lastPlotWidth_ = 0.0;
  double lastPlotHeight_ = 0.0;
  double reservedLabelWidth_ = 0.0;
  std::size_t buyFillCount_ = 0;
  std::size_t sellFillCount_ = 0;
  QString emptyStateMessage_;
  std::optional<double> stopLossPrice_;
  std::optional<double> takeProfitPrice_;
  std::optional<double> originalStopLossPrice_;
  std::optional<double> originalTakeProfitPrice_;
  std::vector<core::Bar> bars_;
  std::vector<QPointF> cachedBuyMarkerPoints_;
  std::vector<QPointF> cachedSellMarkerPoints_;
  std::unordered_map<std::int64_t, double> slotByTimestamp_;
  struct IndicatorPaneState final {
    QChart *chart = nullptr;
    QChartView *view = nullptr;
    QValueAxis *axisX = nullptr;
    QValueAxis *axisY = nullptr;
    std::optional<std::pair<double, double>> fixedRange;
  };
  struct IndicatorSeriesState final {
    QLineSeries *series = nullptr;
    std::string paneId;
  };
  std::unordered_map<std::string, IndicatorPaneState> indicatorPanes_;
  std::unordered_map<std::string, IndicatorSeriesState> indicatorSeries_;
  QSplitter *chartStackSplitter_ = nullptr;
  QVBoxLayout *chartStackLayout_ = nullptr;
  QWidget *priceStack_ = nullptr;
  std::size_t presentedBarCount_ = 0;
  std::size_t renderedFirstBar_ = 0;
  std::size_t renderedEndBar_ = 0;
};

} // namespace bte::frontend

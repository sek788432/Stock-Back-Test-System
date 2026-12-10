#include "ReplayTabStyle.h"

#include "DesktopTabStyle.h"

namespace bte::frontend {

QString replayTabStyleSheet() {
  return desktopTabStyleSheet() + QStringLiteral(R"(
    #replayChartPanel,
    #replayPlaybackBar,
    #replayTradeLogPanel,
    #replayContextPanel {
      background: #0b1724;
      border: 1px solid #233a52;
      border-radius: 6px;
    }
    #replayChartPanel {
      margin-top: 10px;
      padding-top: 12px;
    }
    #replayTab QGroupBox::title {
      color: #f4f8fb;
      subcontrol-origin: margin;
      left: 12px;
      padding: 0 6px;
      font-size: 16px;
      font-weight: 700;
    }
    #replayPageFocusIndicator {
      background: transparent;
      border: 2px solid #7ed6c3;
      border-radius: 4px;
    }
    #replayTitleLabel {
      color: #f6fbff;
      font-size: 20px;
      font-weight: 800;
    }
    #replayModeSourceLabel {
      color: #f4f8fb;
      font-size: 14px;
      font-weight: 700;
    }
    #replayResultStatusLabel {
      color: #89a6bd;
      font-size: 12px;
    }
    #replayResultLabel,
    #replayResultTimeframeLabel,
    #replayBarOnlyPreviewLabel {
      color: #9fc9ed;
      font-weight: 700;
    }
    #replaySubtitleLabel {
      color: #89a6bd;
      font-size: 12px;
      font-weight: 600;
    }
    #replayTab QToolButton {
      min-width: 64px;
      padding: 5px;
    }
    #replaySetupToggleButton {
      background: transparent;
      border: 0;
      color: #9fc9ed;
      min-height: 26px;
      font-weight: 700;
      min-width: 148px;
      padding: 3px 6px;
    }
    #replaySetupToggleButton:focus {
      border: 2px solid #7ed6c3;
    }
    #replayChartTradeSplitter::handle {
      background: #52708a;
      border-radius: 2px;
      height: 6px;
      margin: 2px 40px;
    }
    #replayStepBackButton,
    #replayStepForwardButton,
    #replayZoomOutButton,
    #replayZoomInButton,
    #replayZoomResetButton {
      background: #0a1826;
      border: 1px solid #52708a;
      color: #cfe0ee;
    }
    #replayZoomResetButton {
      min-width: 58px;
    }
    #replayProgressBar {
      background: #07111b;
      border: 1px solid #52708a;
      border-radius: 5px;
      color: transparent;
      max-height: 14px;
    }
    #replayProgressBar::chunk {
      background: #27b6c7;
      border-radius: 5px;
    }
    #replayVolumePlaceholder {
      background: #07111b;
      border: 1px solid #233a52;
      border-radius: 6px;
      color: #aebfd0;
      font-size: 15px;
      font-weight: 700;
    }
    #replayPortfolioBox QLabel {
      background: #07111b;
      border: 1px solid #233a52;
      border-radius: 5px;
      color: #dce9f5;
      padding: 8px 10px;
    }
    #replayTradeLogTitle {
      color: #f4f8fb;
      font-size: 15px;
      font-weight: 700;
    }
    #replayTradeLogTable {
      border: 0;
    }
  )");
}

} // namespace bte::frontend

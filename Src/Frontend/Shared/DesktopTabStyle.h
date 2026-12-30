#pragma once

#include <QString>

namespace bte::frontend {

inline QString desktopTabStyleSheet() {
  return QStringLiteral(R"(
    QWidget#pythonStrategyTab,
    QWidget#backtestTab,
    QWidget#resultsTab,
    QWidget#replayTab,
    QWidget#tradingTab,
    QWidget#marketMonitorTab {
      background: #07111b;
      color: #dce9f5;
      font-family: "SF Pro Text", "Segoe UI", Arial;
      font-size: 13px;
    }
    QLabel {
      color: #d9e2ec;
    }
    #pythonStrategyScrollArea,
    #pythonStrategyScrollContent,
    #backtestScrollArea,
    #backtestScrollContent,
    #replayScrollArea,
    #replayScrollContent,
    #marketMonitorScrollArea,
    #marketMonitorScrollContent {
      background: #07111b;
      border: 0;
    }
    #pythonStrategyDetailsPanel,
    #resultsDetailsPanel,
    #backtestTab QGroupBox,
    #replayTab QGroupBox,
    #tradingTab QGroupBox,
    #marketMonitorTab QGroupBox,
    #replayChartPanel,
    #replayPlaybackBar,
    #replayTradeLogPanel {
      background: #0b1724;
      border: 1px solid #233a52;
      border-radius: 7px;
    }
    #backtestTab QGroupBox,
    #replayTab QGroupBox,
    #tradingTab QGroupBox,
    #marketMonitorTab QGroupBox,
    #replayChartPanel {
      margin-top: 10px;
      padding-top: 12px;
    }
    #backtestTab QGroupBox::title,
    #replayTab QGroupBox::title,
    #tradingTab QGroupBox::title,
    #marketMonitorTab QGroupBox::title {
      color: #8ed6df;
      left: 12px;
      padding: 0 5px;
    }
    #pythonStrategyTitleLabel,
    #backtestTitleLabel,
    #resultsDetailsTitleLabel,
    #tradingPageTitle,
    #tradingOrderTicketTitle,
    #marketMonitorTitleLabel,
    #pythonStrategyParametersTitleLabel,
    #pythonStrategyStateTitleLabel,
    #pythonStrategyDiagnosticsTitleLabel {
      color: #f4f8fb;
      font-size: 15px;
      font-weight: 700;
    }
    #pythonStrategyTitleLabel,
    #backtestTitleLabel,
    #tradingPageTitle,
    #marketMonitorTitleLabel {
      font-size: 20px;
      font-weight: 800;
    }
    #pythonStrategyDescriptionLabel,
    #backtestScopeLabel {
      color: #9bb2c8;
    }
    #marketMonitorStatusLabel,
    #tradingStatusLabel {
      color: #b8cadb;
    }
    QLineEdit,
    QComboBox,
    QDateEdit,
    QDoubleSpinBox,
    QSpinBox {
      background: #0d1d2c;
      border: 1px solid #52708a;
      border-radius: 5px;
      color: #e8f1f8;
      min-height: 30px;
      padding: 4px 9px;
      selection-background-color: #1464d9;
    }
    QPlainTextEdit,
    QTableWidget,
    QTableView {
      background: #07111b;
      alternate-background-color: #0b1724;
      border: 1px solid #233a52;
      color: #dce9f5;
      gridline-color: #233a52;
      selection-background-color: #145fc7;
    }
    QHeaderView {
      background: #111f2f;
      border: 0;
    }
    QHeaderView::section {
      background: #111f2f;
      border: 0;
      border-right: 1px solid #263f59;
      color: #dce9f5;
      font-weight: 700;
      padding: 7px;
    }
    QPushButton,
    QToolButton {
      background: #0d1d2c;
      border: 1px solid #52708a;
      border-radius: 6px;
      color: #dce9f5;
      min-height: 30px;
      padding: 5px 12px;
    }
    QPushButton:hover:enabled,
    QToolButton:hover:enabled {
      background: #1a3145;
      border-color: #71899a;
    }
    QToolButton:checked {
      background: #162b3f;
      border-color: #72d4d5;
      color: #e8f1f8;
    }
    QPushButton:pressed:enabled,
    QToolButton:pressed:enabled {
      background: #0a1420;
    }
    QPushButton:disabled,
    QToolButton:disabled,
    QLineEdit:disabled,
    QComboBox:disabled,
    QDateEdit:disabled,
    QDoubleSpinBox:disabled,
    QSpinBox:disabled {
      background: #263747;
      border-color: #71899a;
      color: #9baab7;
    }
    QPushButton:focus,
    QToolButton:focus,
    QComboBox:focus,
    QDateEdit:focus,
    QDoubleSpinBox:focus,
    QSpinBox:focus,
    QLineEdit:focus,
    QPlainTextEdit:focus,
    QTableWidget:focus,
    QTableView:focus,
    QSlider:focus {
      border: 2px solid #7ed6c3;
    }
    #pythonStrategyUseInBacktestButton:enabled,
    #backtestRunButton:enabled,
    #resultsOpenReplayButton:enabled,
    #replayLoadButton:enabled,
    #replayPlayPauseButton:enabled,
    #marketMonitorStartButton:enabled {
      background: #176e78;
      border-color: #72d4d5;
      color: #ffffff;
      font-weight: 700;
    }
    #pythonStrategyUseInBacktestButton:hover:enabled,
    #backtestRunButton:hover:enabled,
    #resultsOpenReplayButton:hover:enabled,
    #replayLoadButton:hover:enabled,
    #replayPlayPauseButton:hover:enabled,
    #marketMonitorStartButton:hover:enabled {
      background: #1d747d;
      border-color: #7ed6c3;
    }
    #pythonStrategyUseInBacktestButton:focus,
    #backtestRunButton:focus,
    #resultsOpenReplayButton:focus,
    #replayLoadButton:focus,
    #replayPlayPauseButton:focus,
    #marketMonitorStartButton:focus {
      border: 2px solid #ffffff;
    }
  )");
}

} // namespace bte::frontend

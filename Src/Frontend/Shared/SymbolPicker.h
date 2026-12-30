#pragma once

#include <QComboBox>
#include <QCompleter>
#include <QLineEdit>
#include <QObject>
#include <QString>

namespace bte::frontend::internal {

[[nodiscard]] inline bool commitSymbolInput(QComboBox &picker) {
  const auto index =
      picker.findText(picker.currentText().trimmed(), Qt::MatchFixedString);
  if (index < 0) {
    return false;
  }
  picker.setCurrentIndex(index);
  picker.setEditText(picker.itemText(index));
  return true;
}

inline void configureSymbolPicker(QComboBox &picker) {
  picker.setEditable(true);
  picker.setInsertPolicy(QComboBox::NoInsert);
  picker.completer()->setCaseSensitivity(Qt::CaseInsensitive);
  picker.completer()->setFilterMode(Qt::MatchContains);
  picker.lineEdit()->setPlaceholderText(QObject::tr("Type or select a symbol"));
  picker.setMinimumContentsLength(6);
  picker.setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
  QObject::connect(picker.lineEdit(), &QLineEdit::editingFinished, &picker,
                   [&picker] { static_cast<void>(commitSymbolInput(picker)); });
}

} // namespace bte::frontend::internal

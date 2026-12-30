#pragma once

#include <QColor>
#include <QImage>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>

namespace bte::test::contrast {

inline double relativeLuminance(const QColor &color) {
  const auto linearize = [](const int channel) {
    const auto normalized = static_cast<double>(channel) / 255.0;
    return normalized <= 0.04045 ? normalized / 12.92
                                 : std::pow((normalized + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * linearize(color.red()) + 0.7152 * linearize(color.green()) +
         0.0722 * linearize(color.blue());
}

inline double ratio(const QColor &first, const QColor &second) {
  const auto firstLuminance = relativeLuminance(first);
  const auto secondLuminance = relativeLuminance(second);
  return (std::max(firstLuminance, secondLuminance) + 0.05) /
         (std::min(firstLuminance, secondLuminance) + 0.05);
}

inline QColor dominantInteriorColor(const QImage &image) {
  auto counts = std::map<QRgb, std::size_t>{};
  for (auto y = 3; y < image.height() - 3; ++y) {
    for (auto x = 3; x < image.width() - 3; ++x) {
      ++counts[image.pixel(x, y)];
    }
  }
  const auto mostFrequent = std::ranges::max_element(
      counts, {}, [](const auto &entry) { return entry.second; });
  return QColor::fromRgb(mostFrequent->first);
}

inline QColor brightestInteriorColor(const QImage &image) {
  auto brightest = QColor{};
  auto brightestLuminance = -1.0;
  for (auto y = 3; y < image.height() - 3; ++y) {
    for (auto x = 3; x < image.width() - 3; ++x) {
      const auto color = image.pixelColor(x, y);
      const auto luminance = relativeLuminance(color);
      if (luminance > brightestLuminance) {
        brightest = color;
        brightestLuminance = luminance;
      }
    }
  }
  return brightest;
}

inline QColor mostContrastingVerticalEdgeColor(const QImage &image,
                                               const QColor &interior) {
  auto mostContrasting = QColor{};
  auto highestContrast = 0.0;
  const auto edgeWidth = std::min(6, image.width() / 4);
  for (auto y = 3; y < image.height() - 3; ++y) {
    for (auto x = 0; x < edgeWidth; ++x) {
      const auto color = image.pixelColor(x, y);
      const auto contrast = ratio(color, interior);
      if (contrast > highestContrast) {
        mostContrasting = color;
        highestContrast = contrast;
      }
    }
  }
  return mostContrasting;
}

} // namespace bte::test::contrast

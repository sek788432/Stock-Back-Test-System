#pragma once

#include <atomic>
#include <cstdint>
#include <ios>

namespace bte::data::testing {

enum class CsvFailurePoint : std::uint8_t {
  none,
  looseRead,
  symbolRead,
  open,
  empty,
  read,
  manifestRead,
};

#if defined(BTE_ENABLE_TEST_HOOKS)
inline std::atomic<CsvFailurePoint> csvFailurePoint{CsvFailurePoint::none};

inline void failCsvAt(const CsvFailurePoint point) noexcept {
  csvFailurePoint.store(point);
}

inline void clearCsvFailure() noexcept { failCsvAt(CsvFailurePoint::none); }

[[nodiscard]] inline bool
consumeCsvFailure(const CsvFailurePoint point) noexcept {
  auto expected = point;
  return csvFailurePoint.compare_exchange_strong(expected,
                                                 CsvFailurePoint::none);
}
#else
[[nodiscard]] constexpr bool consumeCsvFailure(CsvFailurePoint) noexcept {
  return false;
}
#endif

inline void applyCsvFailure(std::ios &stream, const CsvFailurePoint point) {
  if (consumeCsvFailure(point)) {
    stream.setstate(std::ios::badbit);
  }
}

} // namespace bte::data::testing

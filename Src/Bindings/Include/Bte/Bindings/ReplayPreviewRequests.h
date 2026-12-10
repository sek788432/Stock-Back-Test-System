#pragma once

#include "Bte/Core/Bar.h"
#include "Bte/Core/Result.h"

#include <QDate>
#include <QObject>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace bte::bindings {

/// Runs an explicitly requested CSV preview off the UI thread and publishes
/// only the newest result on this object's thread.
class ReplayPreviewRequests final : public QObject {
public:
  using PreviewResult = core::Result<std::vector<core::Bar>>;
  using PreviewCallback = std::function<void(PreviewResult)>;

  explicit ReplayPreviewRequests(QObject *parent = nullptr);
  ~ReplayPreviewRequests() override;
  ReplayPreviewRequests(const ReplayPreviewRequests &) = delete;
  ReplayPreviewRequests &operator=(const ReplayPreviewRequests &) = delete;
  ReplayPreviewRequests(ReplayPreviewRequests &&) = delete;
  ReplayPreviewRequests &operator=(ReplayPreviewRequests &&) = delete;

  std::uint64_t request(QString symbol, QString schemaName, QDate start,
                        QDate end, PreviewCallback callback);
  void cancel() noexcept;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace bte::bindings

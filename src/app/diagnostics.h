#pragma once
// Maintenance owns writes; the web task only copies and augments the snapshot.
#include <atomic>

#include "diag/history.h"
#include "platform/rtos.h"

namespace app {

class Diagnostics {
 public:
  bool begin(hal::IKeyValueStore& kv, uint32_t boot, const diag::RestartInfo& restart);
  void checkpoint(hal::IKeyValueStore& kv, const diag::DiagnosticSample& sample, uint32_t nowMs);
  diag::DiagnosticHistory snapshot(const diag::DiagnosticSample& sample);
  bool checkpointOk() const { return checkpointOk_.load(); }

 private:
  platform::Mutex mutex_;
  diag::DiagnosticHistory history_;
  std::atomic<bool> checkpointOk_{false};
  bool dirty_ = false;  // maintenance task only
  diag::DiagnosticCheckpoint schedule_;
};

}  // namespace app

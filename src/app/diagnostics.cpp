#include "app/diagnostics.h"

namespace app {

bool Diagnostics::begin(hal::IKeyValueStore& kv, uint32_t boot, const diag::RestartInfo& restart) {
  if (!mutex_.ensure()) return false;
  history_.load(kv);
  history_.beginBoot(boot, restart);
  checkpointOk_ = history_.save(kv);
  dirty_ = !checkpointOk_.load();
  return true;
}

void Diagnostics::checkpoint(hal::IKeyValueStore& kv, const diag::DiagnosticSample& sample, uint32_t nowMs) {
  diag::DiagnosticHistory copy;
  {
    platform::LockGuard lock(mutex_);
    dirty_ = history_.sample(sample) || dirty_;
    if (!schedule_.due(nowMs, dirty_)) return;
    copy = history_;
  }
  // NVS may block: never hold the snapshot lock across flash I/O.
  schedule_.attempted(nowMs);
  checkpointOk_ = copy.save(kv);
  dirty_ = !checkpointOk_.load();
}

diag::DiagnosticHistory Diagnostics::snapshot(const diag::DiagnosticSample& sample) {
  diag::DiagnosticHistory copy;
  {
    platform::LockGuard lock(mutex_);
    copy = history_;
  }
  copy.sample(sample);
  return copy;
}

}  // namespace app

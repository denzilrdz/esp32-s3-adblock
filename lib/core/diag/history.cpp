#include "diag/history.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace diag {

static_assert(sizeof(DiagnosticBoot) == 96);
static_assert(sizeof(DiagnosticHistory) == 780);

void DiagnosticHistory::load(const hal::IKeyValueStore& kv) {
  const DiagnosticHistory empty;
  DiagnosticHistory stored;
  size_t len = 0;
  if (!kv.getBlob(kDiagnosticKey, reinterpret_cast<uint8_t*>(&stored), sizeof(stored), len) ||
      len != sizeof(stored) || stored.count > kDiagnosticBoots) {
    *this = empty;
    return;
  }
  for (size_t i = 0; i < stored.count; ++i) {
    const auto& boot = stored.boots[i];
    if (boot.resetCause > static_cast<uint32_t>(ResetCause::kCpuLockup) ||
        !std::memchr(boot.restartNote, 0, sizeof(boot.restartNote)) ||
        !std::memchr(boot.blocklistFailure, 0, sizeof(boot.blocklistFailure))) {
      *this = empty;
      return;
    }
  }
  *this = stored;
}

bool DiagnosticHistory::save(hal::IKeyValueStore& kv) const {
  return kv.setBlob(kDiagnosticKey, reinterpret_cast<const uint8_t*>(this), sizeof(*this));
}

void DiagnosticHistory::beginBoot(uint32_t boot, const RestartInfo& restart) {
  const size_t retained = std::min<size_t>(count, kDiagnosticBoots - 1);
  std::copy_backward(boots, boots + retained, boots + retained + 1);
  count = static_cast<uint32_t>(retained + 1);
  boots[0] = DiagnosticBoot{};
  boots[0].boot = boot;
  boots[0].resetCause = static_cast<uint32_t>(restart.cause);
  if (restart.cause == ResetCause::kSoftware)
    std::snprintf(boots[0].restartNote, sizeof(boots[0].restartNote), "%.*s",
                  static_cast<int>(sizeof(restart.note) - 1), restart.note);
}

bool DiagnosticHistory::sample(const DiagnosticSample& in) {
  if (!count) return false;
  auto& boot = boots[0];
  const DiagnosticBoot before = boot;
  const uint32_t oldMin = lifetimeHeapMin;
  const uint32_t oldPsramMin = lifetimePsramMin;
  if (in.wifiDisconnects >= boot.wifiDisconnects && in.wifiDisconnects) {
    boot.wifiDisconnects = in.wifiDisconnects;
    boot.wifiReason = in.wifiReason;
  }
  boot.upstreamFailures = std::max(boot.upstreamFailures, in.upstreamFailures);
  if (in.blocklistFailures >= boot.blocklistFailures && in.blocklistFailures) {
    boot.blocklistFailures = in.blocklistFailures;
    std::snprintf(boot.blocklistFailure, sizeof(boot.blocklistFailure), "%s", in.blocklistFailure);
  }
  boot.heapMin = std::min(boot.heapMin, in.heapMin);
  lifetimeHeapMin = std::min(lifetimeHeapMin, boot.heapMin);
  boot.psramMin = std::min(boot.psramMin, in.psramMin);
  lifetimePsramMin = std::min(lifetimePsramMin, boot.psramMin);
  return oldMin != lifetimeHeapMin || oldPsramMin != lifetimePsramMin ||
         std::memcmp(&before, &boot, sizeof(boot)) != 0;
}

}  // namespace diag

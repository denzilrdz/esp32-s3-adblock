#pragma once
// Bounded diagnostics across firmware boots. No allocation, clock or task dependencies.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "diag/restart.h"
#include "hal/kv_store.h"
#include "util/compact_json.h"

namespace diag {

constexpr size_t kDiagnosticBoots = 8;
constexpr uint32_t kUnknownHeap = UINT32_MAX;
constexpr uint32_t kDiagnosticCheckpointMs = 15 * 60 * 1000;
constexpr const char* kDiagnosticKey = "diag_hist_v1";

// First sample after one minute, thereafter at most one flash write every 15
// minutes and only when data has changed. Unsigned subtraction handles millis wrap.
class DiagnosticCheckpoint {
 public:
  bool due(uint32_t nowMs, bool dirty) const {
    return dirty && nowMs - lastAttemptMs_ >= (first_ ? 60000 : kDiagnosticCheckpointMs);
  }
  void attempted(uint32_t nowMs) {
    first_ = false;
    lastAttemptMs_ = nowMs;
  }

 private:
  uint32_t lastAttemptMs_ = 0;
  bool first_ = true;
};

struct DiagnosticSample {
  uint32_t wifiDisconnects = 0;
  uint32_t wifiReason = 0;  // last non-local disconnect reason
  uint32_t upstreamFailures = 0;
  uint32_t blocklistFailures = 0;
  uint32_t heapMin = kUnknownHeap;
  uint32_t psramMin = kUnknownHeap;
  const char* blocklistFailure = "never";
};

// Fixed-width fields with no implicit padding, stored in the versioned NVS blob.
// The reset reason describes the event that STARTED this boot; the counters describe
// activity DURING it. No client names, addresses, query names, URLs or crash dumps.
struct DiagnosticBoot {
  uint32_t boot = 0;
  uint32_t resetCause = 0;
  uint32_t wifiDisconnects = 0;
  uint32_t wifiReason = 0;
  uint32_t upstreamFailures = 0;
  uint32_t blocklistFailures = 0;
  uint32_t heapMin = kUnknownHeap;
  uint32_t psramMin = kUnknownHeap;
  char restartNote[40] = {};
  char blocklistFailure[24] = {};
};

struct DiagnosticHistory {
  uint32_t count = 0;
  uint32_t lifetimeHeapMin = kUnknownHeap;
  uint32_t lifetimePsramMin = kUnknownHeap;
  DiagnosticBoot boots[kDiagnosticBoots] = {};  // newest first

  // Missing, malformed or incompatible storage starts with an empty history.
  void load(const hal::IKeyValueStore& kv);
  bool save(hal::IKeyValueStore& kv) const;
  void beginBoot(uint32_t boot, const RestartInfo& restart);
  // Merge absolute since-boot counters, not deltas. Repeated samples cannot double
  // count. Returns true only if a persisted value actually changed.
  bool sample(const DiagnosticSample& in);
};

// Report serialization is shared between the dashboard and the downloaded report.
// CompactJson escapes restart notes; all other strings are fixed diagnostic codes.
template <typename Buffer>
void writeDiagnosticHistory(util::CompactJson<Buffer>& j, const DiagnosticHistory& history,
                            bool checkpointOk) {
  const auto q = [](const char* s) { return util::JsonQuoted{s, std::strlen(s)}; };
  const auto heap = [&j](uint32_t value) {
    if (value == kUnknownHeap)
      j << "null";
    else
      j << value;
  };
  j << "{\"schema\":1,\"checkpointOk\":" << (checkpointOk ? "true" : "false")
    << ",\"checkpointIntervalS\":" << kDiagnosticCheckpointMs / 1000 << ",\"lifetimeHeapMin\":";
  heap(history.lifetimeHeapMin);
  j << ",\"lifetimePsramMin\":";
  heap(history.lifetimePsramMin);
  j << ",\"boots\":[";
  for (size_t i = 0; i < history.count; ++i) {
    const auto& boot = history.boots[i];
    if (i) j << ",";
    j << "{\"boot\":" << boot.boot
      << ",\"restartCause\":" << q(resetCauseName(resetCauseFromIdf(static_cast<int>(boot.resetCause))))
      << ",\"restartNote\":" << q(boot.restartNote) << ",\"wifiDisconnects\":" << boot.wifiDisconnects
      << ",\"lastWifiReason\":" << boot.wifiReason << ",\"upstreamFailures\":" << boot.upstreamFailures
      << ",\"blocklistFailures\":" << boot.blocklistFailures
      << ",\"lastBlocklistFailure\":" << q(boot.blocklistFailure) << ",\"heapMin\":";
    heap(boot.heapMin);
    j << ",\"psramMin\":";
    heap(boot.psramMin);
    j << "}";
  }
  j << "]}";
}

}  // namespace diag

#pragma once
// The bodies of GET /metrics (Prometheus text format 0.0.4) and GET /api/summary (JSON for Home
// Assistant), ARCHITECTURE.md §4.6. Whoever has the read-only key can read them, so they hold
// numbers, switches and fixed codes only: never a device, an address, a name that was looked up,
// a rule or a setting. The key in Prometheus is often readable by more people than the dashboard.
//
// Pure, like diag/health.h: the web task gathers the inputs, these write into its buffer.

#include <cstddef>
#include <cstdint>

#include "diag/health.h"
#include "diag/history.h"

namespace diag {

struct MetricsInput {
  HealthInput health;
  // DNS totals since the start that /api/health doesn't have.
  uint32_t tcp = 0;
  uint32_t local = 0;
  uint32_t rewritten = 0;
  uint32_t byProfile = 0;
  uint32_t invalid = 0;
  uint32_t stale = 0;
  uint32_t sendFailed = 0;
  // Names are those of config::buildChain() ("cloudflare-dot", "custom-doh"), never an address.
  const upstream::UpstreamStatus* upstreams = nullptr;
  size_t upstreamCount = 0;
};

// Names, types and labels are what people build graphs and alarms on: add, never rename. The
// longest text, with every upstream and the largest numbers, is checked against the cap in
// test_metrics. Both return the length, or 0 if `cap` is too small.
constexpr size_t kMetricsCap = 12 * 1024;
size_t writeMetrics(const MetricsInput& in, const char* version, const char* build, char* out, size_t cap);

// `today` is null while it isn't known what day it is.
constexpr size_t kSummaryCap = 1280;
size_t writeSummaryJson(const HealthInput& in, const HourTotals* today, const char* version, char* out,
                        size_t cap);

}  // namespace diag

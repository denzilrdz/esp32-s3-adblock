#include "diag/metrics.h"

#include <cmath>

#include "util/fixed_writer.h"

namespace diag {

namespace {

class Metrics {
 public:
  Metrics(char* out, size_t cap) : w_(out, cap) {}

  void counter(const char* name, uint32_t v, const char* help) {
    head(name, "counter", help);
    sample(name, v);
  }
  void gauge(const char* name, uint32_t v, const char* help) {
    head(name, "gauge", help);
    sample(name, v);
  }
  // Without a value there is no sample: a 0 would be a measurement.
  void gauge(const char* name, bool known, double v, const char* help) {
    head(name, "gauge", help);
    if (known && std::isfinite(v)) w_.add("adblock_%s %.6g\n", name, v);
  }
  void head(const char* name, const char* type, const char* help) {
    w_.add("# HELP adblock_%s %s\n# TYPE adblock_%s %s\n", name, help, name, type);
  }
  void labelled(const char* name, const char* label, const char* value, uint32_t v) {
    w_.add("adblock_%s{%s=\"%s\"} %lu\n", name, label, value, static_cast<unsigned long>(v));
  }
  util::FixedWriter& raw() { return w_; }

 private:
  void sample(const char* name, uint32_t v) {
    w_.add("adblock_%s %lu\n", name, static_cast<unsigned long>(v));
  }
  util::FixedWriter w_;
};

bool usable(upstream::HealthState s) {  // as in anyEncryptedHealthy()
  return s != upstream::HealthState::kDown && s != upstream::HealthState::kProbing;
}

const char* yes(bool v) {
  return v ? "true" : "false";
}

}  // namespace

size_t writeMetrics(const MetricsInput& in, const char* version, const char* build, char* out, size_t cap) {
  if (!out || cap == 0) return 0;
  const HealthInput& h = in.health;
  const HealthReport report = evaluateHealth(h);
  VersionText ver, bld;
  copyVersion(version, ver);
  copyVersion(build, bld);

  Metrics m(out, cap);
  m.head("build_info", "gauge", "Always 1; the firmware is in the labels.");
  m.raw().add("adblock_build_info{version=\"%s\",build=\"%s\"} 1\n", ver, bld);
  m.gauge("healthy", report.ok(), "1 if there is no issue (adblock_issue).");
  m.head("issue", "gauge", "1 for each issue there is now; the codes of /api/health.");
  for (size_t i = 0; i < kHealthIssueCount; i++)
    m.labelled("issue", "code", healthIssueCode(1u << i), (report.issues >> i) & 1u);
  m.gauge("uptime_seconds", h.uptimeS, "Time since the last start.");
  m.counter("boots_total", h.bootCount, "Starts of the board, kept over restarts.");
  m.counter("crashes_total", h.crashCount, "Starts after a crash, kept over restarts.");

  m.gauge("blocking_enabled", h.blockingOn, "0 while blocking is paused for everyone.");
  m.gauge("blocklist_names", h.entries, "Names on the blocklist.");
  m.gauge("blocklist_update_ok", h.lastUpdateOk, "1 if the latest update of the blocklist worked.");
  m.head("blocklist_updated_timestamp_seconds", "gauge", "When the blocklist was last updated.");
  if (h.lastSuccessUnix > 0)
    m.raw().add("adblock_blocklist_updated_timestamp_seconds %lld\n",
                static_cast<long long>(h.lastSuccessUnix));

  m.gauge("dns_running", h.dnsRunning, "1 if the DNS service runs.");
  m.gauge("dns_encrypted", h.encryptedHealthy && !h.plainFallback,
          "1 if lookups go out encrypted, 0 if plain DNS is in use or no encrypted server is usable.");
  m.counter("dns_queries_total", h.queries, "Lookups since the last start.");
  m.counter("dns_tcp_queries_total", in.tcp, "Lookups over TCP, part of adblock_dns_queries_total.");
  m.counter("dns_blocked_total", h.blocked,
            "Lookups blocked by a list, a rule or a profile, or because the device is paused.");
  m.counter("dns_profile_blocked_total", in.byProfile, "Part of adblock_dns_blocked_total: by a profile.");
  m.counter("dns_cached_total", h.cached, "Lookups answered from memory.");
  m.counter("dns_stale_total", in.stale,
            "Old answers, as no DNS server answered. Each is also in cached or forwarded.");
  m.counter("dns_forwarded_total", h.forwarded, "Lookups sent to a DNS server.");
  m.counter("dns_local_total", in.local, "Lookups the blocker answered itself.");
  m.counter("dns_redirected_total", in.rewritten, "Lookups that a redirect applied to.");
  m.counter("dns_failed_total", h.servfail, "Lookups without an answer (SERVFAIL).");
  m.counter("dns_refused_total", h.rateLimited, "Lookups of paused devices, or of one that asked too much.");
  m.counter("dns_invalid_total", in.invalid, "Lookups refused because they make no sense.");
  m.counter("dns_dropped_total", h.udpDropped, "Packets dropped without an answer.");
  m.counter("dns_send_failed_total", in.sendFailed, "Answers that could not be sent.");
  m.gauge("dns_answer_seconds", h.answerSamples > 0, h.answerMsAvg / 1000,
          "Average time to an answer over the last 5 minutes.");
  m.gauge("dns_upstream_answer_seconds", h.upstreamSamples > 0, h.upstreamMsAvg / 1000,
          "Average time a DNS server took over the last 5 minutes.");
  m.gauge("cache_entries", h.cacheEntries, "Answers in memory.");

  const auto each = [&](const char* name, auto value) {
    for (size_t i = 0; i < in.upstreamCount; i++)
      m.labelled(name, "upstream", in.upstreams[i].name, value(in.upstreams[i]));
  };
  using Upstream = upstream::UpstreamStatus;
  m.head("upstream_up", "gauge", "0 if this DNS server is down.");
  each("upstream_up", [](const Upstream& u) -> uint32_t { return usable(u.state); });
  m.head("upstream_answers_total", "counter", "Answers of this DNS server since the last start.");
  each("upstream_answers_total", [](const Upstream& u) { return u.stats.ok; });
  m.head("upstream_failures_total", "counter", "Failures of this DNS server since the last start.");
  each("upstream_failures_total", [](const Upstream& u) { return u.stats.failed; });

  m.gauge("heap_free_bytes", h.heapFree, "Free internal memory.");
  m.gauge("heap_min_free_bytes", h.heapMin, "Least free internal memory since the last start.");
  m.gauge("heap_largest_block_bytes", h.heapBlock, "Largest free piece of internal memory.");
  m.gauge("psram_free_bytes", h.psramFree, "Free external memory.");
  m.gauge("storage_used_ratio", h.fsKnown, h.fsUsedPct / 100.0, "Used part of the storage, 0 to 1.");
  m.gauge("sockets_open", h.socketsUsed, "Open network connections, 16 at most.");
  m.gauge("temperature_celsius", h.tempKnown, h.tempC, "Temperature of the chip.");
  m.gauge("wifi_signal_dbm", true, h.rssi, "Wi-Fi signal.");
  m.counter("wifi_reconnects_total", h.wifiReconnects, "Wi-Fi reconnects since the last start.");
  return m.raw().finish();
}

size_t writeSummaryJson(const HealthInput& in, const HourTotals* today, const char* version, char* out,
                        size_t cap) {
  if (!out || cap == 0) return 0;
  const HealthReport report = evaluateHealth(in);
  VersionText ver;
  copyVersion(version, ver);

  util::FixedWriter w(out, cap);
  const auto orNull = [&w](const char* key, bool known, double v) {
    if (known && std::isfinite(v))
      w.add("\"%s\":%.1f", key, v);
    else
      w.add("\"%s\":null", key);
  };
  w.add("{\"ok\":%s,\"issues\":[", yes(report.ok()));
  bool first = true;
  for (size_t i = 0; i < kHealthIssueCount; i++) {
    if (!((report.issues >> i) & 1u)) continue;
    w.add("%s\"%s\"", first ? "" : ",", healthIssueCode(1u << i));
    first = false;
  }
  w.add("],\"version\":\"%s\",\"uptimeS\":%lu,\"blocking\":%s,\"today\":", ver,
        static_cast<unsigned long>(in.uptimeS), yes(in.blockingOn));
  if (today) {
    w.add("{\"queries\":%lu,\"blocked\":%lu,", static_cast<unsigned long>(today->n),
          static_cast<unsigned long>(today->b));
    orNull("blockedPct", true, today->n ? 100.0 * today->b / today->n : 0);
    w.add("}");
  } else {
    w.add("null");
  }
  w.add(",\"sinceStart\":{\"queries\":%lu,\"blocked\":%lu,\"cached\":%lu,\"forwarded\":%lu,\"failed\":%lu},",
        static_cast<unsigned long>(in.queries), static_cast<unsigned long>(in.blocked),
        static_cast<unsigned long>(in.cached), static_cast<unsigned long>(in.forwarded),
        static_cast<unsigned long>(in.servfail));
  orNull("answerMs", in.answerSamples > 0, in.answerMsAvg);
  w.add(",\"encrypted\":%s,\"blocklist\":{\"names\":%lu,\"updateOk\":%s,\"updated\":",
        yes(in.encryptedHealthy && !in.plainFallback), static_cast<unsigned long>(in.entries),
        yes(in.lastUpdateOk));
  if (in.lastSuccessUnix > 0)
    w.add("%lld", static_cast<long long>(in.lastSuccessUnix));
  else
    w.add("null");
  w.add("},\"wifiDbm\":%ld,", static_cast<long>(in.rssi));
  orNull("tempC", in.tempKnown, in.tempC);
  w.add("}");
  return w.finish();
}

}  // namespace diag

#pragma once
// The answer of GET /api/history. Portable, so that it is tested natively;
// src/web/dashboard_history.cpp only adds HTTP. Web task.

#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "diag/history.h"
#include "diag/query_log_api.h"
#include "util/compact_json.h"

namespace diag {

// The longest answer: reserved at once, so that the buffer never grows. An hour has a start,
// four counts and three sums; a name can be all quotes, which JSON writes as two characters.
constexpr size_t kHistoryJsonMax = 256 + History::kHours * (4 + 5 * 11 + 3 * 21) +
                                   History::kDevicesShown * 96 +
                                   History::kTopShown * (2 * dns::kMaxNameText + 64);

// `macOf(ip, mac)` fills in uint8_t[6]; false if it isn't known ("").
template <typename Buffer, typename MacOf>
bool writeHistoryJson(Buffer& out, const HistorySnapshot& s, uint32_t you, MacOf macOf) {
  const auto ms = [](uint64_t us) { return (us + 500) / 1000; };
  char ip[16];
  formatClient(you, ip);
  util::CompactJson<Buffer> j(out, kHistoryJsonMax);
  j << "{\"now\":" << s.now << ",\"you\":\"" << ip << "\",\"hours\":[";
  for (size_t i = 0; i < s.hours; i++) {
    const HourTotals& t = s.hour[i].t;
    j << (i ? ",[" : "[") << s.hour[i].start << "," << t.n << "," << t.b << "," << t.m << "," << t.f << ","
      << ms(t.bUs) << "," << ms(t.mUs) << "," << ms(t.fUs) << "]";
  }
  j << "],\"today\":{\"since\":" << s.since
    << ",\"names\":" << (s.level != QueryLogLevel::kOff ? "true" : "false")
    << ",\"devicesOn\":" << (s.level == QueryLogLevel::kFull ? "true" : "false") << ",\"devices\":[";
  for (size_t i = 0; i < s.devices; i++) {
    const HistorySnapshot::Device& d = s.device[i];
    uint8_t m[6];
    char mac[18] = "";
    if (macOf(d.ip, m))
      snprintf(mac, sizeof(mac), "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
    formatClient(d.ip, ip);
    j << (i ? ",{\"ip\":\"" : "{\"ip\":\"") << ip << "\",\"mac\":\"" << mac << "\",\"n\":" << d.n
      << ",\"b\":" << d.b << "}";
  }
  j << "],\"top\":[";
  for (size_t i = 0; i < s.top; i++) {
    const TopNames::Entry& e = s.name[i];
    formatClient(e.client, ip);
    j << (i ? ",{\"d\":" : "{\"d\":") << (e.len ? util::JsonQuoted{e.name, e.len} : util::JsonQuoted{".", 1})
      << ",\"n\":" << e.count << ",\"ip\":\"" << ip << "\"}";
  }
  j << "]}}";
  return j.ok();
}

}  // namespace diag

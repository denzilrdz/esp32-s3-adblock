#pragma once
// The answer of GET /api/history. Portable, so that it is tested natively;
// src/web/dashboard_history.cpp only adds HTTP. Web task.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "clients/device_store.h"
#include "diag/history.h"
#include "diag/query_log_api.h"
#include "util/compact_json.h"

namespace diag {

// The longest answer: reserved at once, so that the buffer never grows. An hour has a start,
// four counts and three sums, a day its number,
// two counts and its hours; a name can be all quotes, which JSON writes as two characters.
constexpr size_t kHistoryJsonMax =
    256 + History::kHours * (4 + 5 * 11 + 3 * 21) + History::kDays * (3 + 5 + 2 * 11 + 2 * 4) +
    History::kDevicesShown * (128 + 2 * clients::kMaxNameBytes) +
    History::kTopShown * (2 * dns::kMaxNameText + 80 + 2 * clients::kMaxNameBytes);

// `describe(ip, clients::DeviceView&)` says whose address it is; false if that isn't known.
template <typename Buffer, typename Describe>
bool writeHistoryJson(Buffer& out, const HistorySnapshot& s, uint32_t you, Describe describe) {
  clients::DeviceView who;
  const auto name = [&who]() { return util::JsonQuoted{who.name, strlen(who.name)}; };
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
  j << "],\"days\":[";
  for (size_t i = 0; i < s.days; i++) {
    const DayTotals& d = s.day[i];
    j << (i ? ",[" : "[") << d.date << "," << d.n << "," << d.b << "," << d.hours << "," << d.of << "]";
  }
  j << "],\"today\":{\"since\":" << s.since
    << ",\"names\":" << (s.level != QueryLogLevel::kOff ? "true" : "false")
    << ",\"devicesOn\":" << (s.level == QueryLogLevel::kFull ? "true" : "false") << ",\"devices\":[";
  for (size_t i = 0; i < s.devices; i++) {
    const HistorySnapshot::Device& d = s.device[i];
    char mac[clients::kMacText] = "";
    if (!describe(d.ip, who)) who = clients::DeviceView{};
    if (who.key.hasMac) clients::formatMac(who.key.mac, mac);
    formatClient(d.ip, ip);
    j << (i ? ",{\"ip\":\"" : "{\"ip\":\"") << ip << "\",\"mac\":\"" << mac << "\",\"n\":" << d.n
      << ",\"b\":" << d.b << ",\"name\":" << name() << ",\"type\":\"" << clients::deviceTypeName(who.type)
      << "\"}";
  }
  j << "],\"top\":[";
  for (size_t i = 0; i < s.top; i++) {
    const TopNames::Entry& e = s.name[i];
    formatClient(e.client, ip);
    if (!e.client || !describe(e.client, who)) who = clients::DeviceView{};
    j << (i ? ",{\"d\":" : "{\"d\":") << (e.len ? util::JsonQuoted{e.name, e.len} : util::JsonQuoted{".", 1})
      << ",\"n\":" << e.count << ",\"ip\":\"" << ip << "\",\"name\":" << name() << "}";
  }
  j << "]}}";
  return j.ok();
}

}  // namespace diag

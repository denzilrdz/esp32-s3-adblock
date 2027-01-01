#pragma once
// The help page and the rest of the blocker (ARCHITECTURE.md §5.12): what is true for the device that
// asks, and what the owner's answer may change. src/web/dashboard_help.cpp only passes on what came
// in and sends what comes back, so that every decision is made here, where it is tested.

#include <algorithm>
#include <memory>

#include "clients/device_store.h"
#include "diag/why.h"
#include "family/profile_store.h"
#include "help/help_desk.h"
#include "help/help_page.h"
#include "help/list_pause.h"
#include "rules/rule_list.h"

namespace help {

struct Blocker {
  clients::DeviceStore& devices;
  const family::ProfileStore& profiles;
  diag::IWhySources& why;  // as they are now: LastingSources are made here
  const dns::LocalZoneOptions& zones;
  uint32_t router;  // address of the network's router, 0 = none
  bool listLoaded, blockingOn;
};

// The device behind the address `ip`, now.
Situation situationOf(const Blocker& b, uint32_t ip);
// The address that the device has now.
uint32_t addressOf(const Blocker& b, const clients::DeviceKey& k);
// What holds for a name and a device apart from pauses, bedtimes and bans.
bool explainLasting(const Blocker& b, const char* name, uint32_t ip, diag::WhyReport& out);

// A name or profile given (or taken) since somebody asked counts now, not only from the next time on.
void refreshKnown(HelpDesk& desk, const Blocker& b);
// These two after that: for the dashboard's badge, and POST /api/help/clear.
size_t waiting(HelpDesk& desk, const Blocker& b);
void clear(HelpDesk& desk, const Blocker& b, bool onlyUnknown);

// POST /help/ask.
Reply askFrom(HelpDesk& desk, const Blocker& b, uint32_t ip, const char* site, size_t siteLen,
              const char* key, size_t keyLen);

// The owner's custom rules. Each returns the HTTP status; it words everything but 200 itself, and
// what an allow rule does.
class IOwnRules {
 public:
  virtual ~IOwnRules() = default;
  virtual int storage() = 0;  // 200: it can be read
  // All block rules, also after a start that left them on flash: 200 only if they are complete
  // and in use.
  virtual int completeBlocks(rules::RuleListPtr& out) = 0;
  virtual int allow(const char* name, uint32_t seconds, uint32_t ip) = 0;  // 0: for good
};

// POST /api/help/answer. With an empty text: `rules` has the words. After an allow rule a text comes
// after those words. Unless it is 200 the request still waits.
Reply answerRequest(HelpDesk* desk, const Blocker& b, IOwnRules& rules, const char* id, const char* name,
                    const char* answer);

// GET /api/help. False: no memory.
template <typename Buffer>
bool writeRequests(Buffer& out, HelpDesk* desk, bool on, const Blocker& b) {
  const std::unique_ptr<diag::WhyReport> report(new (std::nothrow) diag::WhyReport());
  const std::unique_ptr<Request> r(new (std::nothrow) Request());
  if (!report || !r) return false;
  if (desk) refreshKnown(*desk, b);
  util::CompactJson<Buffer> j(out, 1024);
  j << "{\"on\":" << (on ? "true" : "false") << ",\"max\":" << static_cast<uint32_t>(HelpDesk::kMaxRequests)
    << ",\"asks\":[";
  uint32_t after = 0, left = 0;
  for (bool first = true; desk && desk->next(after, *r); first = false) {
    r->from.key.ip = addressOf(b, r->from.key);
    if (!explainLasting(b, r->name, r->from.key.ip, *report)) *report = diag::WhyReport{};
    if (!first) j << ",";
    writeRequest(j, *r, report->now, report->noAnswer);
  }
  j << "],\"paused\":[";
  size_t cursor = 0, listed = 0;
  clients::DeviceKey who;
  uint32_t shown[HelpDesk::kMaxVisitors];
  while (desk && desk->nextPaused(cursor, who, left)) {
    // As the DNS path sees it: its profile may forbid it by now, or the address be somebody else's. A
    // device can have two entries, by its address and by its MAC.
    const uint32_t ip = addressOf(b, who);
    left = listPaused(*desk, b.devices, b.profiles, ip, b.devices.profileOf(ip));
    if (!left || std::find(shown, shown + listed, ip) != shown + listed) continue;
    b.devices.whoIs(ip, who);
    if (listed) j << ",";
    shown[listed++] = ip;
    writePaused(j, who, left);
  }
  j << "]}";
  return j.ok();
}

}  // namespace help

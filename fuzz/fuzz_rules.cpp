// libFuzzer target: the small rule files read back from flash and the names typed on
// the dashboard: DNS rewrites, timed allow rules, banned clients, custom rule domains, names
// for GET /api/why, reboot mode.

#include <cstddef>
#include <cstdint>
#include <string>

#include "clients/ban_list.h"
#include "diag/why.h"
#include "dns/rewrite_reply.h"
#include "rules/rewrites.h"
#include "rules/rule_domain.h"
#include "rules/timed_allow.h"
#include "sched/reboot_schedule.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size == 0) return 0;
  const uint8_t mode = data[0];  // which file or field the rest of the input is
  const std::string text(reinterpret_cast<const char*>(data) + 1, size - 1);

  switch (mode % 4) {
    case 0: {  // rewrites.txt or allow_until.txt, then lookups and a save
      static rules::TimedAllowTable timed;
      (void)timed.parse(text.data(), text.size());
      rules::AllowClock now;
      now.synced = true;
      now.unixNow = 1767225600;
      (void)timed.tick(now);
      static char kept[rules::TimedAllowTable::kMaxTextBytes];
      (void)timed.serialize(nullptr, 0, kept, sizeof(kept));

      static rules::RewriteTable table;
      table.clear();
      table.parse(text.data(), text.size());
      (void)table.activate(1000, 1767225600);
      static rules::RewriteView views[rules::RewriteTable::kMax];
      (void)table.list(views, rules::RewriteTable::kMax, 2000);
      dns::RewriteAnswer answer;
      for (size_t i = 0; i < table.size() && i < 4; ++i) {
        (void)table.resolve(views[i].domain, std::char_traits<char>::length(views[i].domain), 2000, answer);
      }
      static char saved[rules::RewriteTable::kMaxTextBytes];
      size_t written = 0;
      (void)table.serialize(saved, sizeof(saved), written, 2000, true, 1767225601);
      (void)table.purgeExpired(UINT64_MAX / 2);
      break;
    }
    case 1: {  // bans.txt
      clients::BanList bans;
      bans.parse(text.data(), text.size());
      char out[4096];
      (void)bans.serialize(out, sizeof(out));
      break;
    }
    case 2: {  // one rule domain per line, as the rule files and the dashboard
      char out[rules::kMaxRuleDomain + 1];
      size_t start = 0;
      while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        (void)rules::normaliseRuleDomain(text.data() + start, end - start, out, sizeof(out));
        (void)diag::whyName(text.data() + start, end - start, out, sizeof(out));
        start = end + 1;
      }
      break;
    }
    default: {
      sched::RebootMode m;
      (void)sched::parseRebootMode(text.c_str(), m);
      // A rewrite added the way the dashboard does it: "<domain> <target>".
      const size_t sp = text.find(' ');
      if (sp != std::string::npos) {
        rules::RewriteTable t;
        (void)t.add(text.substr(0, sp).c_str(), text.substr(sp + 1).c_str(), mode & 4 ? 60 : 0, 0);
      }
      break;
    }
  }
  return 0;
}

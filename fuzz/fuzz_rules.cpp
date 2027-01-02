// libFuzzer target: the small rule files read back from flash and the names typed on
// the dashboard: DNS rewrites, timed allow rules, banned clients, device names, custom rule domains, names
// for GET /api/why and the help page, reboot mode.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>

#include "blocklist/pattern_set.h"
#include "clients/device_list.h"
#include "diag/why.h"
#include "dns/rewrite_reply.h"
#include "help/help_page.h"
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
    case 1: {  // banned.txt or devices.txt: what is read is saved and read again the same
      static clients::DeviceList list, again;
      static char out[clients::DeviceList::kMaxNamesText], twice[sizeof(out)];
      const bool bans = mode & 4;
      const auto parse = [bans](clients::DeviceList& l, const char* p, size_t n) {
        return bans ? l.parseBans(p, n) : l.parseNames(p, n);
      };
      const auto write = [bans](const clients::DeviceList& l, char* p) {
        return bans ? l.serializeBans(p, sizeof(out)) : l.serializeNames(p, sizeof(out));
      };
      parse(list, text.data(), text.size());
      const size_t n = write(list, out);
      if (!parse(again, out, n)) abort();  // what is written is never taken for damage
      // The same lines: a known MAC may move up to where the line with its address was.
      const auto lines = [](const char* p, size_t len) {
        std::multiset<std::string> all;
        for (size_t at = 0; at < len;) {
          const char* const nl = static_cast<const char*>(memchr(p + at, '\n', len - at));
          if (!nl) abort();  // only whole lines are written
          const size_t end = static_cast<size_t>(nl - p);
          all.emplace(p + at, end - at);
          at = end + 1;
        }
        return all;
      };
      const size_t m = write(again, twice);
      if (again.bans() != list.bans() || again.named() != list.named() || lines(out, n) != lines(twice, m))
        abort();
      // Devices seen with any of these keys.
      for (size_t i = 0; i + 11 <= text.size() && i < 11 * 16; i += 11) {
        clients::DeviceKey k;
        memcpy(&k.ip, text.data() + i, 4);
        memcpy(k.mac, text.data() + i + 4, 6);
        k.hasMac = true;
        k.shared = text[i + 10] & 1;
        const size_t had = list.bans() + list.named();
        (void)list.learn(k, text[i + 10] & 2);
        if (text[i + 10] & 4) (void)list.endSharing(k.mac);
        if (list.bans() + list.named() != had) abort();  // only the owner removes entries
        if (list.bans() > clients::DeviceList::kMaxBans || list.named() > clients::DeviceList::kMaxNamed)
          abort();
      }
      break;
    }
    case 2: {  // one rule domain per line, as the rule files and the dashboard
      char out[rules::kMaxRuleDomain + 1];
      size_t start = 0;
      while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        (void)rules::normaliseRuleDomain(text.data() + start, end - start, out, sizeof(out));
        if (rules::normaliseRule(text.data() + start, end - start, out, sizeof(out))) {
          char again[sizeof(out)];
          if (!rules::normaliseRule(out, strlen(out), again, sizeof(again)) || strcmp(out, again)) abort();
          // A rule covers what its text says with the stars as they are, and the next line is a name.
          const blocklist::Pattern pattern(out, strlen(out));
          if (rules::isPattern(out, strlen(out)) && !pattern.matches(out, strlen(out))) abort();
          (void)pattern.matches(text.data() + end, std::min<size_t>(text.size() - end, 253));
        }
        (void)diag::whyName(text.data() + start, end - start, out, sizeof(out));
        uint64_t key;  // the help page, open to everybody in the network
        (void)help::parseKey(text.data() + start, end - start, key);
        if (help::parseSite(text.data() + start, end - start, out)) {
          char again[sizeof(out)];  // what is shown and set as a rule is in normal form
          if (!rules::normaliseRuleDomain(out, strlen(out), again, sizeof(again)) || strcmp(out, again))
            abort();
        }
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

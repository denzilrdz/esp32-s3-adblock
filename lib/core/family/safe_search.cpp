#include "family/safe_search.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <string_view>

#include "dns/name.h"

namespace family {

namespace {

using std::string_view;

// https://www.google.com/supported_domains without "google.", sorted.
constexpr string_view kGoogle[] = {
    "ad",     "ae",     "al",     "am",     "as",     "at",     "az",     "ba",     "be",     "bf",
    "bg",     "bi",     "bj",     "bs",     "bt",     "by",     "ca",     "cat",    "cd",     "cf",
    "cg",     "ch",     "ci",     "cl",     "cm",     "cn",     "co.ao",  "co.bw",  "co.ck",  "co.cr",
    "co.id",  "co.il",  "co.in",  "co.jp",  "co.ke",  "co.kr",  "co.ls",  "co.ma",  "co.mz",  "co.nz",
    "co.th",  "co.tz",  "co.ug",  "co.uk",  "co.uz",  "co.ve",  "co.vi",  "co.za",  "co.zm",  "co.zw",
    "com",    "com.af", "com.ag", "com.ar", "com.au", "com.bd", "com.bh", "com.bn", "com.bo", "com.br",
    "com.bz", "com.co", "com.cu", "com.cy", "com.do", "com.ec", "com.eg", "com.et", "com.fj", "com.gh",
    "com.gi", "com.gt", "com.hk", "com.jm", "com.kh", "com.kw", "com.lb", "com.ly", "com.mm", "com.mt",
    "com.mx", "com.my", "com.na", "com.ng", "com.ni", "com.np", "com.om", "com.pa", "com.pe", "com.pg",
    "com.ph", "com.pk", "com.pr", "com.py", "com.qa", "com.sa", "com.sb", "com.sg", "com.sl", "com.sv",
    "com.tj", "com.tr", "com.tw", "com.ua", "com.uy", "com.vc", "com.vn", "cv",     "cz",     "de",
    "dj",     "dk",     "dm",     "dz",     "ee",     "es",     "fi",     "fm",     "fr",     "ga",
    "ge",     "gg",     "gl",     "gm",     "gr",     "gy",     "hn",     "hr",     "ht",     "hu",
    "ie",     "im",     "iq",     "is",     "it",     "je",     "jo",     "kg",     "ki",     "kz",
    "la",     "li",     "lk",     "lt",     "lu",     "lv",     "md",     "me",     "mg",     "mk",
    "ml",     "mn",     "mu",     "mv",     "mw",     "ne",     "nl",     "no",     "nr",     "nu",
    "pl",     "pn",     "ps",     "pt",     "ro",     "rs",     "ru",     "rw",     "sc",     "se",
    "sh",     "si",     "sk",     "sm",     "sn",     "so",     "sr",     "st",     "td",     "tg",
    "tl",     "tm",     "tn",     "to",     "tt",     "vu",     "ws",
};
constexpr bool sorted() {
  for (size_t i = 1; i < sizeof(kGoogle) / sizeof(kGoogle[0]); i++)
    if (!(kGoogle[i - 1] < kGoogle[i])) return false;
  return true;
}
static_assert(sorted(), "for the binary search");

struct Alias {
  string_view name;
  const char* target;
};
constexpr Alias kSearch[] = {
    {"www.bing.com", "strict.bing.com"},
    {"edgeservices.bing.com", "strict.bing.com"},
    {"duckduckgo.com", "safe.duckduckgo.com"},
    {"www.duckduckgo.com", "safe.duckduckgo.com"},
    {"start.duckduckgo.com", "safe.duckduckgo.com"},  // as in AdGuard's list; its certificate fits
    {"pixabay.com", "safesearch.pixabay.com"},
    {"search.brave.com", "forcesafe.search.brave.com"},
    {"www.ecosia.org", "strict-safe-search.ecosia.org"},
};
constexpr string_view kYoutube[] = {"www.youtube.com", "m.youtube.com", "youtubei.googleapis.com",
                                    "youtube.googleapis.com", "www.youtube-nocookie.com"};

}  // namespace

const char* safeSearchTarget(const char* name, size_t len, bool search, YoutubeMode youtube) {
  const string_view n(name, len);
  if (youtube != YoutubeMode::kAny)
    for (const string_view y : kYoutube)
      if (n == y)
        return youtube == YoutubeMode::kStrict ? "restrict.youtube.com" : "restrictmoderate.youtube.com";
  if (!search) return nullptr;
  constexpr string_view kPrefix = "www.google.";
  if (n.substr(0, kPrefix.size()) == kPrefix)
    return std::binary_search(std::begin(kGoogle), std::end(kGoogle), n.substr(kPrefix.size()))
               ? "forcesafesearch.google.com"
               : nullptr;
  for (const Alias& a : kSearch)
    if (n == a.name) return a.target;
  return nullptr;
}

bool unsafeSearch(const char* name, size_t len) {
  const string_view n(name, len);
  return n == "html.duckduckgo.com" || n == "lite.duckduckgo.com";
}

bool aliasAnswer(const char* target, dns::RewriteAnswer& out) {
  out.clear();
  out.end = dns::RewriteAnswer::End::kForward;
  uint8_t wire[dns::kMaxNameWire];
  const size_t n = dns::encodeName(target, strlen(target), wire, sizeof(wire));
  return n && out.addHop(wire, n);
}

}  // namespace family

#include "dns/answer_check.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "rules/rewrites.h"
#include "util/bytes.h"

namespace dns {

namespace {

using util::readU16Be;

static_assert(kMaxAnswerChain <= 32, "one bit each in refuseAnswer()");
constexpr uint16_t kSvcIpv4Hint = 4, kSvcIpv6Hint = 6;  // RFC 9460 §14.3.2

// One pass over an answer. Stops at the first record that isn't whole: finalizeForClient() doesn't
// pass such an answer on.
struct Walk {
  Walk(const uint8_t* m, size_t n) : msg(m), len(n) {
    if (len < kHeaderSize) return;
    an = readU16Be(msg + 6);
    left = an + readU16Be(msg + 8) + readU16Be(msg + 10);
    pos = skipName(msg, len, kHeaderSize);
    pos = pos ? pos + 4 : len;
  }
  bool next(Rr& rr) {
    if (!left || !readRr(msg, len, pos, rr)) return false;
    left--;
    at++;
    pos = rr.end;
    return true;
  }
  bool inAnswer() const { return at <= an; }  // the record of the last next()

  const uint8_t* msg;
  size_t len;
  size_t pos = 0;
  uint32_t an = 0, left = 0, at = 0;
};

// The first address of the home among the hints of a SVCB or HTTPS record. `size`: 4 or 16.
const uint8_t* homeHint(const uint8_t* msg, const Rr& rr, size_t& size) {
  size_t p = rr.rdlen > 2 ? skipName(msg, rr.end, rr.rdata + 2) : 0;
  if (!p) return nullptr;
  while (p + 4 <= rr.end) {
    const uint16_t key = readU16Be(msg + p);
    const size_t end = p + 4 + readU16Be(msg + p + 2);
    if (end > rr.end) return nullptr;
    size = key == kSvcIpv4Hint ? 4 : 16;
    if (key == kSvcIpv4Hint || key == kSvcIpv6Hint)
      for (size_t a = p + 4; a + size <= end; a += size)
        if (size == 4 ? isHomeIpv4(msg + a) : isHomeIpv6(msg + a)) return msg + a;
    p = end;
  }
  return nullptr;
}

const uint8_t* homeAddress(const uint8_t* msg, const Rr& rr, size_t& size) {
  size = rr.type == kTypeA ? 4 : 16;
  if (rr.type == kTypeA) return rr.rdlen == 4 && isHomeIpv4(msg + rr.rdata) ? msg + rr.rdata : nullptr;
  if (rr.type == kTypeAaaa) return rr.rdlen == 16 && isHomeIpv6(msg + rr.rdata) ? msg + rr.rdata : nullptr;
  if (rr.type == kTypeHttps || rr.type == kTypeSvcb) return homeHint(msg, rr, size);
  return nullptr;
}

// The name at `off` as lowercase text. A label may have any byte: '?' for those that no rule has, so
// that the rule for a parent still finds it.
bool readTarget(const uint8_t* msg, size_t len, size_t off, AnswerVerdict& out) {
  uint8_t wire[kMaxNameWire];
  size_t n = 0;
  if (!readName(msg, len, off, wire, n)) return false;
  size_t t = 0;
  for (size_t i = 0; wire[i]; i += size_t{1} + wire[i]) {
    if (t) out.target[t++] = '.';
    for (size_t k = 1; k <= wire[i]; k++) {
      const uint8_t c = asciiLower(wire[i + k]);
      out.target[t++] = c > 0x20 && c < 0x7F && c != '.' ? static_cast<char>(c) : '?';
    }
  }
  out.target[t] = 0;
  out.targetLen = static_cast<uint8_t>(t);
  return t != 0;
}

// 0.0.0.0 or ::
bool isNoAddress(const uint8_t* a, size_t size) {
  static const uint8_t kZero[16] = {0};
  return memcmp(a, kZero, size) == 0;
}

bool under(const char* name, size_t len, const char* zone) {
  const size_t z = strlen(zone);
  return len >= z && memcmp(name + len - z, zone, z) == 0 && (len == z || name[len - z - 1] == '.');
}

}  // namespace

bool isHomeIpv4(const uint8_t a[4]) {
  return a[0] == 0 || a[0] == 10 || a[0] == 127 || (a[0] == 100 && (a[1] & 0xC0) == 64) ||
         (a[0] == 169 && a[1] == 254) || (a[0] == 172 && (a[1] & 0xF0) == 16) || (a[0] == 192 && a[1] == 168);
}

bool isHomeIpv6(const uint8_t a[16]) {
  static const uint8_t kZero[12] = {0};
  static const uint8_t kMapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
  static const uint8_t kNat64[12] = {0x00, 0x64, 0xFF, 0x9B};
  if ((a[0] & 0xFE) == 0xFC || (a[0] == 0xFE && (a[1] & 0x80))) return true;
  for (const uint8_t* prefix : {kZero, kMapped, kNat64})  // :: and ::1 are 0.0.0.0 and 0.0.0.1 in ::/96
    if (memcmp(a, prefix, 12) == 0) return isHomeIpv4(a + 12);
  return false;
}

bool mayPointHome(const char* name, size_t len) {
  // RFC 6762 appendix G and what routers use. Nobody can register a name in them.
  // Reverse names: an own resolver adds addresses to its answer. The last two only have names such as
  // 192-168-1-5.<id>.plex.direct with just that address, so nobody can move one into the home.
  static const char* const kZones[] = {"lan",
                                       "internal",
                                       "home.arpa",
                                       "local",
                                       "home",
                                       "corp",
                                       "intranet",
                                       "localdomain",
                                       "private",
                                       "in-addr.arpa",
                                       "ip6.arpa",
                                       "plex.direct",
                                       "direct.quickconnect.to"};
  if (!memchr(name, '.', len)) return true;
  for (const char* zone : kZones)
    if (under(name, len, zone)) return true;
  return false;
}

bool refuseAnswer(IAnswerSources& src, const Query& q, uint32_t clientIpv4, const uint8_t* answer, size_t len,
                  AnswerChecks checks, AnswerVerdict& out) {
  out.why = AnswerVerdict::Why::kFine;
  out.byProfile = false;
  out.targetLen = 0;
  out.target[0] = 0;
  if (!checks.any() || *reinterpret_cast<const uint8_t*>(&clientIpv4) == 127) return false;

  // Most answers end here.
  const bool rebind = checks.rebind && !mayPointHome(q.qname, q.qnameLen);
  bool cname = false;
  const uint8_t* home = nullptr;
  size_t homeSize = 0;
  Rr rr;
  for (Walk w(answer, len); (rebind || w.at < w.an) && w.next(rr);) {
    cname |= checks.cname && w.inAnswer() && rr.type == kTypeCname;
    if (!rebind || (home && !isNoAddress(home, homeSize))) continue;
    size_t size = 0;
    if (const uint8_t* const a = homeAddress(answer, rr, size)) {
      home = a;
      homeSize = size;
    }
  }
  if (!cname && !home) return false;

  const uint8_t profile = src.answerProfile(clientIpv4);
  if (profile && src.answerProfileStep(profile, q.qname, q.qnameLen) == ProfileStep::kAllowed) return false;
  // An allow rule for everyone opens what the lists block, not the limits of a profile.
  const bool allowed = src.answerListStep(q.qname, q.qnameLen) == ListStep::kAllowed;
  if (allowed && !profile) return false;
  if (allowed) home = nullptr;

  if (cname) {
    const bool lists = !allowed && src.blockingOn();
    const bool rulesOnly = lists && src.listPaused(clientIpv4, profile);
    uint32_t profileAllows = 0;  // by the place in the chain
    // The profile for the whole chain, then the lists, so that `out` names a limit if there is one.
    for (const bool limits : {true, false}) {
      if (limits ? !profile : !lists) continue;
      size_t seen = 0, text = 0;
      for (Walk w(answer, len); w.at < w.an && seen < kMaxAnswerChain && w.next(rr);) {
        if (rr.type != kTypeCname) continue;
        const uint32_t bit = 1u << seen++;
        if (!readTarget(answer, len, rr.rdata, out)) continue;
        text += out.targetLen;
        if (text > kMaxChainText) break;
        if (limits) {
          const ProfileStep step = src.answerProfileStep(profile, out.target, out.targetLen);
          if (step == ProfileStep::kAllowed) profileAllows |= bit;
          if (step != ProfileStep::kBlocked) continue;
        } else {
          if (profileAllows & bit) continue;
          const ListStep step = src.answerListStep(out.target, out.targetLen);
          if (step != ListStep::kOwnBlock && (step != ListStep::kMainList || rulesOnly)) continue;
        }
        out.byProfile = limits;
        out.why = AnswerVerdict::Why::kLeadsTo;
        src.recordRefused(clientIpv4);
        return true;
      }
    }
  }
  out.targetLen = 0;
  out.target[0] = 0;
  if (!home) return false;
  out.why = isNoAddress(home, homeSize) ? AnswerVerdict::Why::kNoAddress : AnswerVerdict::Why::kHome;
  out.targetLen = static_cast<uint8_t>(
      homeSize == 4 ? static_cast<size_t>(snprintf(out.target, sizeof(out.target), "%u.%u.%u.%u", home[0],
                                                   home[1], home[2], home[3]))
                    : rules::formatIpv6(home, out.target, sizeof(out.target)));
  src.recordRefused(clientIpv4);
  return true;
}

size_t buildRefusedReply(const Query& q, const AnswerVerdict& v, BlockedReplyOptions opt, uint8_t* out,
                         size_t cap) {
  opt.noAddress = v.why != AnswerVerdict::Why::kLeadsTo;
  return buildBlockedReply(q, opt, out, cap);
}

}  // namespace dns

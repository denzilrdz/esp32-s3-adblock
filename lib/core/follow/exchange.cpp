#include "follow/exchange.h"

#include <cstdio>
#include <cstring>

#include "config/static_ip.h"
#include "follow/wire.h"
#include "util/net.h"

namespace follow {

namespace {

constexpr size_t kMaxHead = 1024;

char lower(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

bool startsWith(const char* text, size_t len, const char* prefix) {
  const size_t n = strlen(prefix);
  if (len < n) return false;
  for (size_t i = 0; i < n; i++)
    if (lower(text[i]) != prefix[i]) return false;
  return true;
}

struct Closing {
  hal::ILink& link;
  ~Closing() { link.close(); }
};

}  // namespace

bool homeAddress(uint32_t ip) {
  return util::isPrivateIpv4(ip) && ip >> 24 != 127;
}

bool parseAddress(const char* text, size_t len, char (&out)[kMaxAddress + 1]) {
  while (len && strchr(" \t\r\n", *text)) text++, len--;
  while (len && strchr(" \t\r\n/", text[len - 1])) len--;
  if (startsWith(text, len, "http://")) text += 7, len -= 7;
  char name[kMaxAddress + 1];
  if (!len || len > kMaxAddress) return false;
  for (size_t i = 0; i < len; i++) name[i] = lower(text[i]);
  name[len] = 0;
  uint32_t ip = 0;
  if (config::parseIpv4(name, ip)) {
    if (!homeAddress(ip)) return false;
    memcpy(out, name, len + 1);
    return true;
  }
  const char* const dot = strchr(name, '.');
  const size_t label = dot ? static_cast<size_t>(dot - name) : len;
  if (dot && strcmp(dot, ".local") != 0) return false;
  if (!label || label + 6 > kMaxAddress || name[0] == '-' || name[label - 1] == '-') return false;
  bool letter = false;  // "12345" is a mistyped address
  for (size_t i = 0; i < label; i++) {
    const bool isLetter = name[i] >= 'a' && name[i] <= 'z';
    letter |= isLetter;
    if (!isLetter && !(name[i] >= '0' && name[i] <= '9') && name[i] != '-') return false;
  }
  if (!letter) return false;
  memcpy(out, name, label);
  memcpy(out + label, ".local", 7);
  return true;
}

bool parseHead(const char* head, size_t len, int& status, size_t& contentLength) {
  if (len < 13 || memcmp(head, "HTTP/1.", 7) != 0 || head[8] != ' ') return false;
  status = 0;
  for (size_t i = 9; i < 12; i++) {
    if (head[i] < '0' || head[i] > '9') return false;
    status = status * 10 + (head[i] - '0');
  }
  bool found = false;
  const char* const end = head + len;
  for (const char* line = head; line < end;) {
    const void* nl = memchr(line, '\n', static_cast<size_t>(end - line));
    const char* const stop = nl ? static_cast<const char*>(nl) : end;
    const auto n = static_cast<size_t>(stop - line);
    if (startsWith(line, n, "transfer-encoding:")) return false;
    if (startsWith(line, n, "content-length:")) {
      if (found) return false;
      size_t v = 0, digits = 0;
      const char* p = line + 15;
      while (p < stop && (*p == ' ' || *p == '\t')) p++;
      for (; p < stop && *p >= '0' && *p <= '9' && digits < 9; p++, digits++)
        v = v * 10 + static_cast<size_t>(*p - '0');
      while (p < stop && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
      if (!digits || p != stop) return false;
      contentLength = v;
      found = true;
    }
    line = stop + 1;
  }
  return found;
}

Exchange exchange(hal::ILink& link, const hal::IClock& clock, uint64_t untilMs, const char* address,
                  uint32_t ownIp, const char* body, size_t bodyLen, util::Memory memory, Answer& out) {
  const auto late = [&] { return clock.monotonicMs() >= untilMs; };
  out.http = 0;
  out.body = util::TextBlock(memory);
  uint32_t ip = 0;
  // The address that is connected to is the one that was checked.
  if (!config::parseIpv4(address, ip) && !link.resolve(address, ip)) return Exchange::kNoName;
  if (!homeAddress(ip)) return Exchange::kNotPrivate;
  if (ip == ownIp) return Exchange::kSelf;
  if (late()) return Exchange::kBroken;
  const Closing closing{link};
  if (!link.open(ip)) return Exchange::kNoAnswer;

  char head[kMaxHead];
  const int headLen = snprintf(head, sizeof(head),
                               "POST %s HTTP/1.1\r\nHost: %s\r\nX-Requested-With: adblock\r\n"
                               "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n"
                               "Connection: close\r\n\r\n",
                               kPullPath, address, static_cast<unsigned>(bodyLen));
  const auto send = [&](const char* p, size_t n) {
    while (n) {
      if (late()) return false;
      const int r = link.write(p, n);
      if (r == hal::ILink::kNothingYet) continue;
      if (r <= 0 || static_cast<size_t>(r) > n) return false;
      p += r;
      n -= static_cast<size_t>(r);
    }
    return true;
  };
  if (!send(head, static_cast<size_t>(headLen)) || !send(body, bodyLen)) return Exchange::kBroken;

  size_t have = 0, headEnd = 0;
  while (!headEnd) {
    if (late() || have == sizeof(head)) return Exchange::kBroken;
    const int r = link.read(head + have, sizeof(head) - have);
    if (r == hal::ILink::kNothingYet) continue;
    if (r <= 0 || static_cast<size_t>(r) > sizeof(head) - have) return Exchange::kBroken;
    const size_t from = have > 3 ? have - 3 : 0;
    have += static_cast<size_t>(r);
    for (size_t i = from; i + 4 <= have && !headEnd; i++)
      if (memcmp(head + i, "\r\n\r\n", 4) == 0) headEnd = i + 4;
  }
  size_t length = 0;
  int status = 0;
  if (!parseHead(head, headEnd, status, length)) return Exchange::kBroken;
  out.http = status;
  if (status != 200) return Exchange::kOk;  // its text doesn't matter
  if (length < kReplyOverhead || length > kMaxReply || have - headEnd > length) return Exchange::kBroken;
  if (!out.body.reserve(length)) return Exchange::kNoMemory;
  if (!out.body.append(head + headEnd, have - headEnd)) return Exchange::kNoMemory;
  while (out.body.size() < length) {
    if (late()) return Exchange::kBroken;
    const size_t left = length - out.body.size();
    const int r = link.read(head, left < sizeof(head) ? left : sizeof(head));
    if (r == hal::ILink::kNothingYet) continue;
    if (r <= 0 || static_cast<size_t>(r) > left) return Exchange::kBroken;
    if (!out.body.append(head, static_cast<size_t>(r))) return Exchange::kNoMemory;
  }
  return Exchange::kOk;
}

}  // namespace follow

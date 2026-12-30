#include "rules/timed_allow.h"

#include <cstdio>
#include <cstring>

namespace rules {

namespace {

// Rounding both clocks to seconds makes the end wobble by 1 s, NTP corrections by less.
constexpr int64_t kClockStepSeconds = 2;

bool parseDigits(const char* s, size_t len, int64_t& out) {
  if (len == 0 || len > 15) return false;
  int64_t v = 0;
  for (size_t i = 0; i < len; i++) {
    if (s[i] < '0' || s[i] > '9') return false;
    v = v * 10 + (s[i] - '0');
  }
  out = v;
  return true;
}

uint32_t secondsLeft(uint64_t endsMs, uint64_t nowMs) {
  return nowMs >= endsMs ? 0 : static_cast<uint32_t>((endsMs - nowMs + 999) / 1000);
}

// Splits "<domain> <from> <until>" (single spaces, as serialize() writes it).
bool parseLine(const char* s, size_t len, TimedAllowTable::Entry& e) {
  const char* const end = s + len;
  const auto space = [end](const char* p) {
    return static_cast<const char*>(p < end ? memchr(p, ' ', static_cast<size_t>(end - p)) : nullptr);
  };
  const char* a = space(s);
  const char* b = a ? space(a + 1) : nullptr;
  if (!b) return false;
  const size_t n = static_cast<size_t>(a - s);
  if (!normaliseRuleDomain(s, n, e.domain, sizeof(e.domain)) || strlen(e.domain) != n ||
      memcmp(e.domain, s, n) != 0)
    return false;
  e.len = static_cast<uint8_t>(n);
  e.pending = e.restored = true;
  return parseDigits(a + 1, static_cast<size_t>(b - a - 1), e.from) &&
         parseDigits(b + 1, static_cast<size_t>(end - b - 1), e.until) && e.until > e.from &&
         e.until - e.from <= kMaxAllowSeconds;
}

}  // namespace

bool parseAllowSeconds(const char* s, size_t len, uint32_t& out) {
  int64_t v;
  if (!parseDigits(s, len, v) || v < kMinAllowSeconds || v > kMaxAllowSeconds) return false;
  out = static_cast<uint32_t>(v);
  return true;
}

AllowClock readAllowClock(const hal::IClock& clock) {
  AllowClock c;
  c.nowMs = clock.monotonicMs();
  c.synced = clock.wallClockSynced();
  if (c.synced) c.unixNow = clock.unixTime();
  return c;
}

int TimedAllowTable::find(const char* domain, size_t len) const {
  for (size_t i = 0; i < count_; i++)
    if (entries_[i].len == len && memcmp(entries_[i].domain, domain, len) == 0) return static_cast<int>(i);
  return -1;
}

void TimedAllowTable::erase(size_t i) {
  for (size_t k = i + 1; k < count_; k++) entries_[k - 1] = entries_[k];
  count_--;
}

void TimedAllowTable::drop(size_t i) {
  if (entries_[i].until) changes_++;
  erase(i);
}

bool TimedAllowTable::takeOver(const char* domain, size_t len) {
  const int i = find(domain, len);
  if (i < 0) return false;
  drop(static_cast<size_t>(i));
  return true;
}

TimedAllowTable::Edit TimedAllowTable::planAdd(const char* domain, size_t len, uint32_t seconds,
                                               const AllowClock& now) const {
  Edit e;
  e.adds = true;
  if (len == 0 || len > kMaxRuleDomain) {
    e.status = RuleStatus::kInvalidDomain;
    return e;
  }
  const int same = find(domain, len);
  size_t others = 0;
  for (size_t i = 0; i < count_; i++)
    if (static_cast<int>(i) != same && !over(entries_[i], now.nowMs)) others++;
  if (others >= kMax) {
    e.status = RuleStatus::kListFull;
    return e;
  }
  memcpy(e.entry.domain, domain, len);
  e.entry.len = static_cast<uint8_t>(len);
  e.entry.endsMs = now.nowMs + uint64_t{seconds} * 1000;
  if (now.synced) {
    e.entry.from = now.unixNow;
    e.entry.until = now.unixNow + seconds;
  }
  e.save = now.synced || (same >= 0 && entries_[same].until);
  return e;
}

TimedAllowTable::Edit TimedAllowTable::planRemove(const char* domain, size_t len) const {
  Edit e;
  const int i = find(domain, len);
  if (i < 0) {
    e.status = RuleStatus::kNotFound;
    return e;
  }
  e.entry = entries_[i];
  e.save = entries_[i].until != 0;
  return e;
}

size_t TimedAllowTable::serialize(const Edit* edit, uint64_t nowMs, char* out, size_t cap) const {
  size_t written = 0;
  const auto line = [&](const Entry& e) {
    if (e.until <= e.from || over(e, nowMs)) return;
    char buf[kMaxRuleDomain + 48];
    const int n = snprintf(buf, sizeof(buf), "%s %lld %lld\n", e.domain, static_cast<long long>(e.from),
                           static_cast<long long>(e.until));
    if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf) || static_cast<size_t>(n) > cap - written) return;
    memcpy(out + written, buf, static_cast<size_t>(n));
    written += static_cast<size_t>(n);
  };
  const int replaced = edit ? find(edit->entry.domain, edit->entry.len) : -1;
  for (size_t i = 0; i < count_; i++)
    if (static_cast<int>(i) != replaced) line(entries_[i]);
  if (edit && edit->adds) line(edit->entry);
  return written;
}

void TimedAllowTable::apply(const Edit& edit, uint64_t nowMs) {
  if (edit.status != RuleStatus::kOk) return;
  const int same = find(edit.entry.domain, edit.entry.len);
  if (same >= 0) erase(static_cast<size_t>(same));  // the edit's save has this
  if (!edit.adds) return;
  for (size_t i = count_; i-- > 0;)
    if (over(entries_[i], nowMs)) drop(i);
  if (count_ < kMax) entries_[count_++] = edit.entry;
}

size_t TimedAllowTable::parse(const char* text, size_t len) {
  count_ = 0;
  saved_ = changes_;
  for (size_t start = 0; start < len && count_ < kMax;) {
    size_t end = start;
    while (end < len && text[end] != '\n') end++;
    Entry& e = entries_[count_];  // counts only if it is valid
    e = Entry{};
    if (parseLine(text + start, end - start, e) && find(e.domain, e.len) < 0) count_++;
    start = end + 1;
  }
  return count_;
}

TimedAllowTable::Tick TimedAllowTable::tick(const AllowClock& now, const Ended& ended) {
  Tick t;
  const auto end = [&](size_t i) {
    if (ended) ended(entries_[i].domain, entries_[i].len);
    drop(i);
    t.ended++;
  };
  for (size_t i = count_; i-- > 0;) {
    Entry& e = entries_[i];
    if (over(e, now.nowMs)) {
      end(i);
    } else if (!now.synced || !e.until) {
      continue;
    } else if (e.pending) {
      if (now.unixNow < e.from || now.unixNow >= e.until) {
        drop(i);
        t.dropped++;
        continue;
      }
      e.pending = false;
      e.endsMs = now.nowMs + static_cast<uint64_t>(e.until - now.unixNow) * 1000;
      t.started++;
    } else {
      if (e.restored) {
        if (now.unixNow >= e.until) {
          end(i);
          continue;
        }
        const uint64_t endsMs = now.nowMs + static_cast<uint64_t>(e.until - now.unixNow) * 1000;
        if (endsMs < e.endsMs) e.endsMs = endsMs;
      }
      const int64_t until = now.unixNow + static_cast<int64_t>((e.endsMs - now.nowMs) / 1000);
      if (until - e.until > kClockStepSeconds || e.until - until > kClockStepSeconds) {
        e.from = now.unixNow;
        e.until = until;
        changes_++;
      }
    }
  }
  return t;
}

bool TimedAllowTable::active(const char* domain, size_t len, uint64_t nowMs, uint32_t& left) const {
  const int i = find(domain, len);
  if (i < 0 || entries_[i].pending) return false;
  left = secondsLeft(entries_[i].endsMs, nowMs);
  return true;
}

size_t TimedAllowTable::list(TimedAllowView* out, size_t max, uint64_t nowMs) const {
  size_t n = 0;
  for (size_t i = 0; i < count_ && n < max; i++) {
    const Entry& e = entries_[i];
    if (over(e, nowMs)) continue;
    TimedAllowView& v = out[n++];
    memcpy(v.domain, e.domain, e.len + size_t{1});
    v.pending = e.pending;
    v.secondsLeft = e.pending ? 0 : secondsLeft(e.endsMs, nowMs);
  }
  return n;
}

}  // namespace rules

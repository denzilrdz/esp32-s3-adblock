#include "diag/history.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>
#include <type_traits>

#include "util/bytes.h"
#include "util/crc32.h"

namespace diag {

namespace {

constexpr uint32_t kHourS = 3600;
constexpr uint64_t kHourMs = 3600 * 1000;
// Starts below this are not unix time but uptime in seconds, plus one (0 = slot not used).
constexpr uint32_t kMinUnix = 1000000000;
// Today's lists may begin this much before midnight: a clock that drifts, or is put right by
// a few seconds, must not empty them. The same limit tells such a step from a wrong clock.
constexpr int64_t kSlackS = 300;

constexpr uint8_t kMagic[4] = {'A', 'D', 'H', 'T'};
constexpr uint32_t kVersion = 1;
constexpr uint64_t kMaxSum = (1ull << 48) - 1;  // of an hour's times on flash

class Guard {
 public:
  explicit Guard(hal::ILock& l) : l_(l) { l_.lock(); }
  ~Guard() { l_.unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;

 private:
  hal::ILock& l_;
};

void addTo(HourTotals& to, const HourTotals& t) {
  to.n += t.n;
  to.b += t.b;
  to.m += t.m;
  to.f += t.f;
  to.bUs += t.bUs;
  to.mUs += t.mUs;
  to.fUs += t.fUs;
}

uint32_t fileCrc(const uint8_t* file, size_t len) {
  return util::crc32Update(util::crc32(file, 12), file + History::kHeaderBytes, len - History::kHeaderBytes);
}

}  // namespace

struct History::Tables {
  uint32_t starts[kSlots];  // apart from the totals: a search reads 832 bytes, not 9 KB
  HourTotals hours[kSlots];
  uint32_t devices;  // in use
  uint32_t ip[kDevices], n[kDevices], b[kDevices];
};

namespace {

constexpr size_t aligned(size_t n) {
  return (n + 7) & ~size_t{7};
}

}  // namespace

size_t History::bytes() {
  return aligned(sizeof(Tables)) + TopNames::tableBytes();
}

History::History(void* mem, hal::ILock& lock, const hal::IClock& clock, QueryLogLevel level, uint32_t seed)
    : t_(static_cast<Tables*>(mem)),
      lock_(lock),
      clock_(clock),
      level_(level),
      names_(mem ? reinterpret_cast<TopNames::Table*>(static_cast<uint8_t*>(mem) + aligned(sizeof(Tables)))
                 : nullptr,
             seed) {
  if (!t_) return;
  memset(mem, 0, bytes());  // PSRAM keeps an earlier boot's names over a software restart
  names_.clear();
  listsFromMs_ = clock_.monotonicMs();
  startUptimeHours();
}

void History::startUptimeHours() {
  const uint64_t now = clock_.monotonicMs();
  countIn(static_cast<uint32_t>(now / 1000) + 1, true);
  nextStart_ = t_->starts[run_] + kHourS;
  hourEndMs_ = now + kHourMs;
}

size_t History::find(uint32_t start) const {
  for (size_t i = 0; i < kSlots; i++)
    if (t_->starts[i] == start) return i;
  return kSlots;
}

// Makes `start` the running hour: the one there is, or a new one in place of the oldest. If it
// `begins` now, nothing can have been counted in it, except by a clock that was ahead.
void History::countIn(uint32_t start, bool begins) {
  size_t i = find(start);
  if (i == kSlots) {
    i = next_;
    next_ = (next_ + 1) % kSlots;
    t_->starts[i] = start;
    t_->hours[i] = HourTotals{};
  } else if (begins && start != again_) {
    t_->hours[i] = HourTotals{};
  }
  run_ = i;
  changes_++;
}

// The hour, and maybe the day, that tick() saw coming is over.
void History::rollIfDue(uint64_t nowMs) {
  if (nowMs < hourEndMs_) return;
  if (dayEnds_) {
    restartLists(hourEndMs_);
    wholeDay_ = true;
    midnight_ = nextStart_;
    wipe_ = true;
  }
  dayEnds_ = false;  // of the hour after it only tick() knows
  // More than one hour only if nothing at all happened for that long.
  const uint64_t missed = (nowMs - hourEndMs_) / kHourMs;
  countIn(nextStart_ + static_cast<uint32_t>(missed) * kHourS, true);
  nextStart_ = t_->starts[run_] + kHourS;
  hourEndMs_ += (missed + 1) * kHourMs;
}

void History::restartLists(uint64_t fromMs) {
  memset(t_->ip, 0, sizeof(t_->ip));
  memset(t_->n, 0, sizeof(t_->n));
  memset(t_->b, 0, sizeof(t_->b));
  t_->devices = 0;
  names_.clear();
  listsFromMs_ = fromMs;
  wholeDay_ = false;
  changes_++;
}

// A new device takes the place of the one with the fewest lookups when all are taken: with
// more than kDevices addresses a day the quietest are missing, the busy ones are exact.
void History::countDevice(uint32_t ip, bool blocked) {
  size_t i = 0;
  while (i < t_->devices && t_->ip[i] != ip) i++;
  if (i == t_->devices) {
    if (i < kDevices)
      t_->devices++;
    else
      i = static_cast<size_t>(std::min_element(t_->n, t_->n + kDevices) - t_->n);
    t_->ip[i] = ip;
    t_->n[i] = 0;
    t_->b[i] = 0;
  }
  t_->n[i]++;
  if (blocked) t_->b[i]++;
}

void History::addressChanged(uint32_t from, uint32_t to) {
  if (!t_ || from == to) return;
  Guard g(lock_);
  size_t a = 0, b = 0;
  while (a < t_->devices && t_->ip[a] != from) a++;
  while (b < t_->devices && t_->ip[b] != to) b++;
  if (a < t_->devices) {
    if (b == t_->devices) {
      t_->ip[a] = to;
    } else {
      t_->n[b] += t_->n[a];
      t_->b[b] += t_->b[a];
      const size_t last = --t_->devices;
      t_->ip[a] = t_->ip[last];
      t_->n[a] = t_->n[last];
      t_->b[a] = t_->b[last];
    }
    changes_++;  // a reader copies one entry per lock
  }
  names_.changeClient(from, to);
}

void History::record(uint32_t clientIpv4, const char* name, size_t nameLen, QueryOutcome outcome, uint32_t us,
                     QueryReason reason) {
  if (!t_ || *reinterpret_cast<const uint8_t*>(&clientIpv4) == 127) return;
  const uint64_t now = clock_.monotonicMs();
  const bool blocked = outcome == QueryOutcome::kBlocked;
  if (nameLen > dns::kMaxNameText) nameLen = dns::kMaxNameText;
  const bool named = blocked && reason != QueryReason::kClosed;
  const uint32_t hash = named ? names_.hash(name, nameLen) : 0;

  Guard g(lock_);
  rollIfDue(now);
  recorded_++;
  HourTotals& h = t_->hours[run_];
  h.n++;
  if (blocked) {
    h.b++;
    h.bUs += us;
  } else if (outcome == QueryOutcome::kCached) {
    h.m++;
    h.mUs += us;
  } else if (outcome == QueryOutcome::kForwarded) {
    h.f++;
    h.fUs += us;
  }
  if (level_ == QueryLogLevel::kOff) return;
  const bool full = level_ == QueryLogLevel::kFull;
  if (full) countDevice(clientIpv4, blocked);
  if (named) names_.add(name, nameLen, hash, full ? clientIpv4 : 0);
}

// One name per lock: the DNS tasks wait for it.
void History::wipeNames() {
  for (size_t i = 0; i < TopNames::kNames; i++) {
    Guard g(lock_);
    names_.wipeUnused(i);
  }
}

void History::setLevel(QueryLogLevel level) {
  if (!t_) {
    level_ = level;
    return;
  }
  {
    Guard g(lock_);
    if (level == level_) return;
    level_ = level;
    restartLists(clock_.monotonicMs());
  }
  wipeNames();
}

void History::clearLists() {
  if (!t_) return;
  {
    Guard g(lock_);
    restartLists(clock_.monotonicMs());
  }
  wipeNames();
}

uint32_t History::hourStart(int64_t at) const {
  const util::CivilTime t = clock_.localTimeAt(at);
  return static_cast<uint32_t>(at - t.minute * 60 - t.second);
}

// The first moment of the local day that holds `at`.
uint32_t History::dayStart(int64_t at) const {
  const util::CivilTime t = clock_.localTimeAt(at);
  int64_t start = at - t.hour * 3600 - t.minute * 60 - t.second;
  // The clock changed since midnight: that is off by the size of the change.
  util::CivilTime zero = t;
  zero.hour = zero.minute = zero.second = 0;
  start -= util::unixFromCivil(clock_.localTimeAt(start), 0) - util::unixFromCivil(zero, 0);
  // 01:00 became 00:00: this is the second midnight of the day, go back to the first.
  const util::CivilTime before = clock_.localTimeAt(start - 1);
  if (before.dateKey() == t.dateKey()) start -= before.hour * 3600 + before.minute * 60 + before.second + 1;
  return static_cast<uint32_t>(start);
}

void History::tick() {
  if (!t_) return;
  const uint64_t nowMs = clock_.monotonicMs();
  const int64_t now = clock_.wallClockSynced() ? clock_.unixTime() : 0;
  if (now < kMinUnix) {
    Guard g(lock_);
    rollIfDue(nowMs);
    return;
  }
  // Time zone arithmetic first, outside the lock.
  const uint32_t hour = hourStart(now), midnight = dayStart(now);
  const int64_t hourEnd = static_cast<int64_t>(hour) + kHourS;
  const bool dayEnds = clock_.localTimeAt(hourEnd).dateKey() != clock_.localTimeAt(now).dateKey();
  bool wipe;
  {
    Guard g(lock_);
    rollIfDue(nowMs);
    const uint32_t running = t_->starts[run_];
    if (!clocked_) {
      clocked_ = true;
      clockedMs_ = nowMs;
      countIn(hour, false);
    } else if (hour > running) {
      // Begins now if it was due anyway, else the clock was put forward into it.
      countIn(hour, hour == nextStart_ && hourEndMs_ - nowMs <= kSlackS * 1000);
    } else if (running > now) {
      if (running - now <= kSlackS) again_ = running;
      countIn(hour, false);
    }  // else: this hour, or a new time zone whose hour began before the running one
    nextStart_ = static_cast<uint32_t>(hourEnd);
    hourEndMs_ = nowMs + static_cast<uint64_t>(hourEnd - now) * 1000;
    dayEnds_ = dayEnds;
    midnight_ = midnight;
    if (now - static_cast<int64_t>((nowMs - listsFromMs_) / 1000) < midnight - kSlackS) {
      restartLists(nowMs);
      wipe_ = true;
    }
    wipe = wipe_;
    wipe_ = false;
  }
  if (wipe) wipeNames();
  if (early_) placeEarlyHours(now, nowMs);
}

// Moves what was counted by uptime to clock hours, one hour per lock.
void History::placeEarlyHours(int64_t now, uint64_t nowMs) {
  const uint32_t clockedS = static_cast<uint32_t>(clockedMs_ / 1000);
  for (size_t i = 0; i < kSlots; i++) {
    uint32_t start;
    {
      Guard g(lock_);
      start = t_->starts[i];
    }
    if (start == 0 || start >= kMinUnix) continue;
    const uint32_t from = start - 1, to = std::min(from + kHourS, std::max(clockedS, from));
    const uint32_t hour = hourStart(now - static_cast<int64_t>(nowMs / 1000) + (from + to) / 2);
    Guard g(lock_);
    if (t_->starts[i] != start) continue;  // made room for a new hour meanwhile
    const size_t same = find(hour);
    if (same == kSlots) {
      t_->starts[i] = hour;
    } else {
      addTo(t_->hours[same], t_->hours[i]);
      t_->starts[i] = 0;
      t_->hours[i] = HourTotals{};
    }
    changes_++;
  }
  early_ = false;
}

uint32_t History::recorded() const {
  if (!t_) return 0;
  Guard g(lock_);
  return recorded_;
}

bool History::clocked() const {
  if (!t_) return false;
  Guard g(lock_);
  return clocked_;
}

size_t History::save(uint8_t* out) const {
  if (!t_) return 0;
  size_t oldest;
  {
    Guard g(lock_);
    oldest = next_;
  }
  uint32_t count = 0;
  uint8_t* p = out + kHeaderBytes;
  for (size_t k = 0; k < kSlots; k++) {
    const size_t i = (oldest + k) % kSlots;
    uint32_t start;
    HourTotals t;
    {
      Guard g(lock_);
      start = t_->starts[i];
      t = t_->hours[i];
    }
    if (start < kMinUnix) continue;
    for (const uint32_t v : {start, t.n, t.b, t.m, t.f}) {
      util::writeU32Le(p, v);
      p += 4;
    }
    for (const uint64_t sum : {t.bUs, t.mUs, t.fUs}) {
      const uint64_t v = std::min(sum, kMaxSum);
      for (int byte = 0; byte < 6; byte++) *p++ = static_cast<uint8_t>(v >> (8 * byte));
    }
    count++;
  }
  if (!count) return 0;
  const size_t len = static_cast<size_t>(p - out);
  memcpy(out, kMagic, 4);
  util::writeU32Le(out + 4, kVersion);
  util::writeU32Le(out + 8, count);
  util::writeU32Le(out + 12, fileCrc(out, len));
  return len;
}

bool History::restore(const uint8_t* data, size_t len) {
  if (!t_ || len < kHeaderBytes || memcmp(data, kMagic, 4) != 0 || util::readU32Le(data + 4) != kVersion)
    return false;
  const uint32_t count = util::readU32Le(data + 8);
  if (count > kSlots || len != kHeaderBytes + count * kHourBytes ||
      util::readU32Le(data + 12) != fileCrc(data, len))
    return false;
  Guard g(lock_);
  memset(t_->starts, 0, sizeof(t_->starts));
  const uint8_t* p = data + kHeaderBytes;
  for (uint32_t i = 0; i < count; i++) {
    HourTotals& t = t_->hours[i];
    t_->starts[i] = util::readU32Le(p);
    t.n = util::readU32Le(p + 4);
    t.b = util::readU32Le(p + 8);
    t.m = util::readU32Le(p + 12);
    t.f = util::readU32Le(p + 16);
    p += 20;
    for (uint64_t* sum : {&t.bUs, &t.mUs, &t.fUs}) {
      *sum = 0;
      for (int byte = 0; byte < 6; byte++) *sum |= static_cast<uint64_t>(*p++) << (8 * byte);
    }
  }
  next_ = count % kSlots;
  startUptimeHours();
  return true;
}

bool History::today(HourTotals& out) const {
  if (!t_) return false;
  for (int attempt = 0; attempt < 3; attempt++) {  // again if an hour or the day changed meanwhile
    uint32_t changes, midnight;
    {
      Guard g(lock_);
      if (!clocked_) return false;
      changes = changes_;
      midnight = midnight_;
    }
    const int64_t now = clock_.unixTime();
    out = HourTotals{};
    for (size_t i = 0; i < kSlots; i++) {
      Guard g(lock_);
      const uint32_t start = t_->starts[i];
      if (start < midnight || (start > now && start != t_->starts[run_])) continue;
      const HourTotals& h = t_->hours[i];
      out.n += h.n;
      out.b += h.b;
      out.m += h.m;
      out.f += h.f;
      out.bUs += h.bUs;
      out.mUs += h.mUs;
      out.fUs += h.fUs;
    }
    Guard g(lock_);
    if (changes == changes_) break;
  }
  return true;
}

bool History::snapshot(HistorySnapshot& out) const {
  if (!t_) return false;
  const uint64_t nowMs = clock_.monotonicMs();
  const int64_t now = clock_.unixTime();
  // Again if an hour or a day changed meanwhile. That is rare; the last try counts anyway.
  for (int attempt = 0; attempt < 3; attempt++) {
    uint32_t changes, midnight, running;
    uint64_t fromMs;
    bool clocked, wholeDay;
    size_t devices;
    {
      Guard g(lock_);
      changes = changes_;
      midnight = midnight_;
      running = t_->starts[run_];
      fromMs = listsFromMs_;
      clocked = clocked_;
      devices = t_->devices;
      wholeDay = wholeDay_;
      out.level = level_;
      // All at once, or a name that rises meanwhile would be there twice. Only as many bytes
      // as the names have.
      out.top = std::min(names_.size(), kTopShown);
      for (size_t i = 0; i < out.top; i++) names_.top(i, out.name[i]);
    }
    out.now = clocked ? static_cast<uint32_t>(now) : 0;
    out.since = 0;
    if (clocked) {
      const int64_t from = now - (nowMs > fromMs ? static_cast<int64_t>((nowMs - fromMs) / 1000) : 0);
      const bool today = from < midnight || (wholeDay && from <= midnight + kSlackS);
      out.since = static_cast<uint32_t>(today ? midnight : from);
    }
    out.hours = 0;
    for (size_t i = 0; clocked && i < kSlots; i++) {
      Guard g(lock_);
      const uint32_t start = t_->starts[i];
      // In the last 8 days; the running hour can be ahead of a clock just put back.
      if (start < kMinUnix || (start > now && start != running) || start + int64_t{kHours} * kHourS <= now)
        continue;
      out.hour[out.hours++] = {start, t_->hours[i]};
    }
    out.devices = 0;
    for (size_t i = 0; i < devices; i++) {
      Guard g(lock_);
      if (i < t_->devices) out.device[out.devices++] = {t_->ip[i], t_->n[i], t_->b[i]};
    }
    Guard g(lock_);
    if (changes == changes_) break;
  }
  using Hour = HistorySnapshot::Hour;
  std::sort(out.hour, out.hour + out.hours, [](const Hour& a, const Hour& b) { return a.start < b.start; });
  if (out.hours > kHours) {  // a new time zone makes hours that overlap
    std::copy(out.hour + (out.hours - kHours), out.hour + out.hours, out.hour);
    out.hours = kHours;
  }
  using Device = HistorySnapshot::Device;
  std::sort(out.device, out.device + out.devices,
            [](const Device& a, const Device& b) { return a.n != b.n ? a.n > b.n : a.ip < b.ip; });
  out.devices = std::min(out.devices, kDevicesShown);
  return true;
}

}  // namespace diag

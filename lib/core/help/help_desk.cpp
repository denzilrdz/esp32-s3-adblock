#include "help/help_desk.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace help {

namespace {

struct Guard {
  explicit Guard(hal::ILock& l) : lock(l) { lock.lock(); }
  ~Guard() { lock.unlock(); }
  hal::ILock& lock;
};

constexpr const char* kAnswers[] = {"waiting", "hour", "always", "no", "done"};

uint32_t secondsUntil(uint64_t ms, uint64_t now) {
  return ms > now ? static_cast<uint32_t>((ms - now + 999) / 1000) : 0;
}

// Its MAC says which device it is, unless several have the same.
bool ownMac(const clients::DeviceKey& k) {
  return k.hasMac && !k.shared;
}
bool sameMac(const clients::DeviceKey& a, const clients::DeviceKey& b) {
  return ownMac(a) && ownMac(b) && !memcmp(a.mac, b.mac, sizeof(a.mac));
}
// The same device as far as anybody knows. By address only if neither has a MAC of its own.
bool same(const clients::DeviceKey& a, const clients::DeviceKey& b) {
  return sameMac(a, b) || (!ownMac(a) && !ownMac(b) && a.ip == b.ip);
}
// For the limits, which a device must not escape by being recognised, or by a new MAC or address.
bool maybeSame(const clients::DeviceKey& a, const clients::DeviceKey& b) {
  return a.ip == b.ip || sameMac(a, b);
}

}  // namespace

const char* answerName(Answer a) {
  return kAnswers[static_cast<size_t>(a) % 5];
}

bool parseAnswer(const char* s, Answer& out) {
  for (size_t i = 1; i < 5; i++) {
    if (strcmp(s, kAnswers[i]) != 0) continue;
    out = static_cast<Answer>(i);
    return true;
  }
  return false;
}

void HelpDesk::setOn(bool on) {
  Guard g(lock_);
  on_ = on;
  if (on) return;
  pausedCount_ = 0;
  for (auto& u : pauses_) u = {};
  for (auto& u : asks_) u = {};
  for (Entry& e : entries_) e.id = 0;
}

// ---- Under the lock

// Seconds until `v` may again, 0: now.
template <size_t N>
uint32_t HelpDesk::waitFor(const Uses<N>& uses, const Visitor& v, uint64_t now) {
  uint32_t wait = 0;
  for (const Use<N>& u : uses)
    if (maybeSame(u.who.key, v.key))
      wait = std::max(wait, secondsUntil(*std::min_element(u.times, u.times + N), now));
  return wait;
}

// The place of `v`, or a free one that it may have. Changes nothing.
template <size_t N>
HelpDesk::Use<N>* HelpDesk::placeFor(Uses<N>& uses, const Visitor& v, uint64_t now) {
  Use<N>* free = nullptr;
  size_t unknown = 0;
  for (Use<N>& u : uses) {
    const bool used = *std::max_element(u.times, u.times + N) > now || u.pausedUntil > now;
    if (used && same(u.who.key, v.key)) return &u;
    if (!used)
      free = &u;
    else
      unknown += !u.who.known;
  }
  return v.known || unknown < kMaxVisitors / 2 ? free : nullptr;
}

template <size_t N>
void HelpDesk::count(Uses<N>& uses, Use<N>& own, const Visitor& v, uint64_t now) {
  if (*std::max_element(own.times, own.times + N) <= now) own = {};
  own.who = v;
  for (Use<N>& u : uses)
    if (maybeSame(u.who.key, v.key)) *std::min_element(u.times, u.times + N) = now + kHourMs;
}

template <size_t N>
void HelpDesk::forgetUnknown(Uses<N>& uses, uint64_t now) {
  for (Use<N>& u : uses) {
    if (u.who.known) continue;
    if (u.pausedUntil > now)
      std::fill(u.times, u.times + N, 0);
    else
      u = {};
  }
}

// A free place, else that of the oldest answered request.
HelpDesk::Entry* HelpDesk::freeEntry(const Visitor& v) {
  Entry *free = nullptr, *answered = nullptr;
  const auto unknown =
      std::count_if(entries_, entries_ + kMaxRequests, [](const Entry& e) { return e.id && !e.who.known; });
  // Then only the place of another unknown one.
  const bool full = !v.known && static_cast<size_t>(unknown) >= kMaxRequests / 2;
  for (Entry& e : entries_) {
    if (!e.id)
      free = full ? nullptr : &e;
    else if (e.answer != Answer::kNone && !(full && e.who.known) &&
             (!answered || e.answeredMs < answered->answeredMs))
      answered = &e;
  }
  return free ? free : answered;
}

void HelpDesk::forgetOld(uint64_t now) {
  for (Entry& e : entries_) {
    const bool open = e.answer == Answer::kNone;
    const uint32_t life = !open ? kHourMs : e.who.known ? kWaitMs : kUnknownWaitMs;
    if (e.id && now - (open ? e.askedMs : e.answeredMs) >= life) e.id = 0;
  }
}

void HelpDesk::countPaused(uint64_t now) {
  pausedCount_ = static_cast<uint32_t>(
      std::count_if(pauses_, pauses_ + kMaxVisitors, [now](const auto& u) { return u.pausedUntil > now; }));
}

void HelpDesk::fill(const Entry& e, uint64_t now, Request& out) const {
  out.id = e.id;
  memcpy(out.name, e.name, sizeof(out.name));
  out.from = e.who;
  out.answer = e.answer;
  out.agoS = static_cast<uint32_t>((now - e.askedMs) / 1000);
  out.leftS = e.answer == Answer::kHour ? secondsUntil(e.answeredMs + kHourMs, now) : 0;
}

// ---- The pause

uint32_t HelpDesk::pausedFor(const clients::DeviceKey& k) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  bool ended = false;
  for (auto& u : pauses_) {
    if (!u.pausedUntil) continue;
    if (u.pausedUntil > now) {
      if (same(u.who.key, k)) return secondsUntil(u.pausedUntil, now);
    } else {
      u.pausedUntil = 0;
      ended = true;
    }
  }
  if (ended) countPaused(now);
  return 0;
}

PauseResult HelpDesk::tryPause(const Visitor& v, uint32_t& waitS, bool doIt) {
  waitS = 0;
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  if (!on_ || !v.key.ip) return PauseResult::kBusy;
  auto* const own = placeFor(pauses_, v, now);
  if (own && own->pausedUntil > now) return PauseResult::kOk;
  waitS = waitFor(pauses_, v, now);
  if (waitS) return PauseResult::kUsedUp;
  if (!own) return PauseResult::kBusy;
  if (!doIt) return PauseResult::kOk;
  count(pauses_, *own, v, now);
  own->pausedUntil = now + kPauseMs;
  countPaused(now);
  return PauseResult::kOk;
}

bool HelpDesk::endPause(const Visitor& v) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  bool ended = false;
  for (auto& u : pauses_) {
    if (!same(u.who.key, v.key)) continue;
    ended |= u.pausedUntil > now;
    u.pausedUntil = 0;
  }
  countPaused(now);
  return ended;
}

// ---- The requests

AskResult HelpDesk::ask(const Visitor& v, uint64_t browser, const char* name, uint32_t& waitS) {
  waitS = 0;
  const size_t len = strlen(name);
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  if (!on_ || !v.key.ip || len > rules::kMaxRuleDomain) return AskResult::kFull;
  forgetOld(now);
  size_t waits = 0;
  Entry* before = nullptr;  // the same, answered: the new one takes its place
  for (Entry& e : entries_) {
    if (!e.id) continue;
    const bool again = e.browser == browser && !strcmp(e.name, name);
    if (e.answer == Answer::kNone) {
      if (again) return AskResult::kOk;
      waits += maybeSame(e.who.key, v.key);
    } else if (again && (v.known || !e.who.known)) {
      before = &e;
    }
  }
  if (waits >= kWaitingPerDevice) return AskResult::kWaiting;
  waitS = waitFor(asks_, v, now);
  if (waitS) return AskResult::kTooOften;
  auto* const own = placeFor(asks_, v, now);
  Entry* const e = before ? before : freeEntry(v);
  if (!own || !e) return AskResult::kFull;
  count(asks_, *own, v, now);
  if (++lastId_ == 0) lastId_ = 1;
  e->id = lastId_;
  e->who = v;
  e->browser = browser;
  e->askedMs = now;
  e->answeredMs = 0;
  e->answer = Answer::kNone;
  memcpy(e->name, name, len + 1);
  return AskResult::kOk;
}

size_t HelpDesk::requestsOf(uint64_t browser, Request (&out)[kShown]) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  forgetOld(now);
  size_t n = 0;
  for (uint32_t before = UINT32_MAX; n < kShown; n++) {
    const Entry* newest = nullptr;
    for (const Entry& e : entries_)
      if (e.id && e.id < before && e.browser == browser && (!newest || e.id > newest->id)) newest = &e;
    if (!newest) break;
    fill(*newest, now, out[n]);
    before = newest->id;
  }
  return n;
}

size_t HelpDesk::waiting() {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  forgetOld(now);
  return static_cast<size_t>(std::count_if(entries_, entries_ + kMaxRequests,
                                           [](const Entry& e) { return e.id && e.answer == Answer::kNone; }));
}

bool HelpDesk::next(uint32_t& after, Request& out) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  forgetOld(now);
  const Entry* oldest = nullptr;
  for (const Entry& e : entries_)
    if (e.id > after && (!oldest || e.id < oldest->id)) oldest = &e;
  if (!oldest) return false;
  fill(*oldest, now, out);
  after = oldest->id;
  return true;
}

bool HelpDesk::find(uint32_t id, Request& out) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  forgetOld(now);
  for (const Entry& e : entries_) {
    if (!id || e.id != id) continue;
    fill(e, now, out);
    return true;
  }
  return false;
}

bool HelpDesk::answer(uint32_t id, Answer a) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  forgetOld(now);
  for (Entry& e : entries_) {
    if (!id || e.id != id || e.answer != Answer::kNone || a == Answer::kNone) continue;
    e.answer = a;
    e.answeredMs = now;
    return true;
  }
  return false;
}

void HelpDesk::clear(bool onlyUnknown) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  for (Entry& e : entries_)
    if (!onlyUnknown || !e.who.known) e.id = 0;
  forgetUnknown(pauses_, now);
  forgetUnknown(asks_, now);
}

bool HelpDesk::nextVisitor(size_t& cursor, Visitor& out) {
  Guard g(lock_);
  while (cursor < kMaxRequests + 2 * kMaxVisitors) {
    const size_t i = cursor++;
    if (i < kMaxRequests) {
      if (!entries_[i].id) continue;
      out = entries_[i].who;
    } else {
      const size_t u = (i - kMaxRequests) / 2;
      out = i % 2 ? pauses_[u].who : asks_[u].who;
    }
    if (out.key.ip) return true;
  }
  return false;
}

void HelpDesk::setKnown(const clients::DeviceKey& k, bool known) {
  Guard g(lock_);
  const auto set = [&](Visitor& v) {
    if (v.key.ip == k.ip && v.key.hasMac == k.hasMac && !memcmp(v.key.mac, k.mac, sizeof(k.mac)))
      v.known = known;
  };
  for (Entry& e : entries_) set(e.who);
  for (auto& u : pauses_) set(u.who);
  for (auto& u : asks_) set(u.who);
}

bool HelpDesk::nextPaused(size_t& cursor, clients::DeviceKey& who, uint32_t& leftS) {
  const uint64_t now = clock_.monotonicMs();
  Guard g(lock_);
  while (cursor < kMaxVisitors) {
    const auto& u = pauses_[cursor++];
    if (u.pausedUntil <= now) continue;
    who = u.who.key;
    leftS = secondsUntil(u.pausedUntil, now);
    return true;
  }
  return false;
}

}  // namespace help

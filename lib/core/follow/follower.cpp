#include "follow/follower.h"

#include <cstdio>
#include <cstring>
#include <initializer_list>

namespace follow {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "follow";

struct Guard {
  explicit Guard(hal::ILock& l) : lock(l) { lock.lock(); }
  ~Guard() { lock.unlock(); }
  hal::ILock& lock;
};

struct Words {
  const char* code;
  const char* text;
};
// In the order of Note.
constexpr Words kNotes[] = {
    {"ok", "up to date"},
    {"connecting", "asking the main blocker for the first time"},
    {"no_name", "no device in this network answers to that name; try the IP address of the main blocker"},
    {"not_private", "that name leads to an address outside of your home network; nothing was sent"},
    {"self", "that is the address of this blocker"},
    {"no_answer", "the main blocker doesn't answer"},
    {"broken", "the connection to the main blocker broke off"},
    {"not_blocker", "something else than a blocker answers at that address"},
    {"old_main", "the main blocker has a firmware that can't be followed yet; update it"},
    {"other_format", "the two blockers don't understand each other; install the same firmware on both"},
    {"wrong_key", "the main blocker doesn't accept this key; make a new one there and enter it here"},
    {"limited", "the main blocker has seen too many wrong keys from here and waits a few minutes"},
    {"foreign", "the answer was not from the main blocker, or was changed on the way; it was thrown away"},
    {"main_storage", "the main blocker can't read its storage, so nothing was copied"},
    {"main_incomplete", "the main blocker couldn't load all of its entries, so nothing was copied"},
    {"main_reset",
     "the main blocker has lost entries or its storage was started again, so nothing was copied; this one "
     "still has its full list: export the settings here first, then check the main blocker, make a new key "
     "there and enter it here"},
    {"main_memory", "the main blocker is short of memory at the moment"},
    {"main_loop", "a rewrite on the main blocker loops, so nothing was copied; change or remove it there"},
    {"main_busy", "the main blocker is busy; asking again soon"},
    {"main_empty",
     "the main blocker has no rules, devices, rewrites or profiles, and this one does, so nothing was "
     "copied; check that you haven't mixed up the two"},
    {"newer_main",
     "the main blocker has a newer firmware with settings that this one doesn't know, so nothing was copied; "
     "update this blocker"},
    {"bad_copy", "the copy from the main blocker can't be used; install the same firmware on both"},
    {"wait_trial", "waiting until the new firmware on this blocker has been checked"},
    {"wait_main", "the main blocker has just started; copying in a few minutes"},
    {"not_saved", "not everything could be saved on this blocker; trying again later"},
    {"memory", "this blocker is short of memory at the moment"},
    {"storage", "this blocker can't read its storage, so nothing was copied"},
};
static_assert(sizeof(kNotes) / sizeof(kNotes[0]) == static_cast<size_t>(Note::kCount));

Note noteOf(Exchange e) {
  switch (e) {
    case Exchange::kNoName: return Note::kNoName;
    case Exchange::kNotPrivate: return Note::kNotPrivate;
    case Exchange::kSelf: return Note::kSelf;
    case Exchange::kNoAnswer: return Note::kNoAnswer;
    case Exchange::kNoMemory: return Note::kMemory;
    default: return Note::kBroken;
  }
}

Note noteOf(Reason r) {
  switch (r) {
    case Reason::kStorage: return Note::kMainStorage;
    case Reason::kIncomplete: return Note::kMainIncomplete;
    case Reason::kReset: return Note::kMainReset;
    case Reason::kLoop: return Note::kMainLoop;
    case Reason::kBusy: return Note::kMainBusy;
    default: return Note::kMainMemory;
  }
}

void digestOf(const config::AppConfig& c, uint8_t (&out)[util::kSha256Size]) {
  util::Sha256 h;
  char text[128];
  for (size_t i = 0; i < config::kKeyCount; i++) {
    if (!copiedSetting(config::kKeys[i]) || !config::fieldText(c, config::kKeys[i], text, sizeof(text)))
      continue;
    h.update(reinterpret_cast<const uint8_t*>(config::kKeys[i]), strlen(config::kKeys[i]) + 1);
    h.update(reinterpret_cast<const uint8_t*>(text), strlen(text) + 1);
  }
  h.finish(out);
}

}  // namespace

const char* noteCode(Note n) {
  return n < Note::kCount ? kNotes[static_cast<size_t>(n)].code : "";
}
const char* noteText(Note n) {
  return n < Note::kCount ? kNotes[static_cast<size_t>(n)].text : "";
}

Follower::Follower(hal::IKeyValueStore& kv, const hal::IClock& clock, hal::IRandom& random, hal::IAead& aead,
                   hal::ILink& link, util::Memory memory, hal::ILock& lock, hal::ILogger& log,
                   const char* version, const char* hostname)
    : kv_(kv),
      clock_(clock),
      random_(random),
      aead_(aead),
      link_(link),
      memory_(memory),
      lock_(lock),
      log_(log),
      version_(version),
      hostname_(hostname) {}

void Follower::begin() {
  okMs_ = clock_.monotonicMs();
  char address[kMaxAddress + 1];
  size_t len = 0;
  if (!kv_.getBlob(kKeyKey, key_.bytes, kKeyBytes, len) || len != kKeyBytes ||
      !kv_.getString(kAddressKey, address, sizeof(address)))
    return;
  uint8_t mark[util::kSha256Size];
  hasRestartMark_ = restarted_ = kv_.getBlob(kRestartKey, mark, sizeof(mark), len);
  if (!kv_.getI64(kLostKey, lostSince_)) lostSince_ = 0;
  uint32_t proven = 0;
  proven_ = kv_.getU32(kProvenKey, proven) && proven == pairing();
  on_ = true;
  note_ = Note::kConnecting;
  const Guard g(lock_);
  configured_ = true;
  job_.generation++;
  memcpy(job_.address, address, sizeof(address));
  job_.keys = deriveKeys(key_);
  nextMs_ = okMs_;
}

void Follower::start(const char (&address)[kMaxAddress + 1], const PairingKey& key) {
  key_ = key;
  note_ = Note::kConnecting;
  failures_ = busy_ = 0;
  takeEmpty_ = proven_ = false;
  everOk_ = changed_ = mainUploaded_ = restartOwed_ = false;
  mainVersion_[0] = 0;
  okMs_ = clock_.monotonicMs();
  util::TextBlock old;  // freed after the lock
  const Guard g(lock_);
  configured_ = true;
  job_.generation++;
  memcpy(job_.address, address, sizeof(address));
  job_.keys = deriveKeys(key);
  memset(job_.revision, 0, kRevision);
  old = std::move(result_.body);
  result_.there = false;
  nextMs_ = okMs_;
}

bool Follower::stop() {
  if (on_) {
    // The key first, and overwritten: only a write proves that the flash follows.
    const uint8_t nothing = 0;
    if (!kv_.setBlob(kKeyKey, &nothing, 1)) return false;
    for (const char* k : {kKeyKey, kAddressKey, kRestartKey, kLostKey, kProvenKey}) kv_.erase(k);
  }
  on_ = proven_ = hasRestartMark_ = restarted_ = false;
  lostSince_ = 0;
  key_ = PairingKey{};
  stale_.store(false);
  util::TextBlock old;
  const Guard g(lock_);
  configured_ = false;
  job_.generation++;
  job_.keys = {};
  old = std::move(result_.body);
  result_.there = false;
  return true;
}

void Follower::askNow(bool takeEmpty) {
  takeEmpty_ = takeEmpty;
  failures_ = busy_ = 0;
  restarted_ = false;  // the owner may try again
  if (note_ != Note::kNone) note_ = Note::kConnecting;
  const Guard g(lock_);
  nextMs_ = clock_.monotonicMs();
}

void Follower::wait(uint32_t ms) {
  const Guard g(lock_);
  nextMs_ = clock_.monotonicMs() + ms;
}

// ---- Maintenance task

bool Follower::due() const {
  const Guard g(lock_);
  return configured_ && !result_.there && clock_.monotonicMs() >= nextMs_;
}

void Follower::poll(uint32_t ownIp) {
  Job job;
  {
    const Guard g(lock_);
    if (!configured_ || result_.there || clock_.monotonicMs() < nextMs_) return;
    job = job_;
    nextMs_ = clock_.monotonicMs() + kEveryMs;  // an askNow() from now on counts again
    asking_ = true;
  }
  if (tokenFor_ != job.generation) {
    memset(token_, 0, sizeof(token_));
    counter_ = 0;
    tokenFor_ = job.generation;
  }
  Result r;
  r.generation = job.generation;
  r.note = ask(job, ownIp, clock_.monotonicMs() + kPollMs, r);
  const Guard g(lock_);
  asking_ = false;
  if (!configured_ || job_.generation != job.generation) return;  // stopped or changed in between
  r.there = true;
  result_ = std::move(r);
}

Note Follower::ask(const Job& job, uint32_t ownIp, uint64_t untilMs, Result& out) {
  // A second time only after a greeting: the main board has started again, or somebody else with this
  // key asked in between.
  for (int i = 0; i < 2; i++) {
    Request q;
    randomBytes(random_, q.challenge, kChallenge);
    memcpy(q.token, token_, kToken);
    q.counter = ++counter_;
    memcpy(q.revision, job.revision, kRevision);
    snprintf(q.version, sizeof(q.version), "%s", version_);
    snprintf(q.host, sizeof(q.host), "%s", hostname_);
    char body[2 + kRequestHex + 1] = "m=";
    char hex[kRequestHex + 1];
    if (!sealRequest(aead_, job.keys, random_, q, hex)) return Note::kMemory;
    memcpy(body + 2, hex, sizeof(hex));

    Answer a;
    const Exchange e =
        exchange(link_, clock_, untilMs, job.address, ownIp, body, sizeof(body) - 1, memory_, a);
    if (e != Exchange::kOk) return noteOf(e);
    // Nobody signs these, so they only say why nothing came.
    if (a.http == 403) return Note::kWrongKey;
    if (a.http == 404) return Note::kOldMain;
    if (a.http == 426) return Note::kOtherFormat;
    if (a.http == 429) return Note::kLimited;
    if (a.http == 507) return Note::kMainMemory;
    if (a.http != 200) return Note::kNotBlocker;
    const char* text = nullptr;
    if (!openReply(aead_, job.keys, q.challenge, a.body.data(), a.body.size(), out.head, text, out.textLen))
      return Note::kForeign;
    out.sealed = true;
    memcpy(token_, out.head.token, kToken);
    counter_ = out.head.counter;
    if (out.head.reply == Reply::kHello) continue;
    if (out.head.reply == Reply::kRefused) return noteOf(out.head.reason);
    if (out.head.reply == Reply::kUnchanged)
      return memcmp(out.head.revision, job.revision, kRevision) == 0 ? Note::kNone : Note::kBadCopy;
    out.textAt = static_cast<size_t>(text - a.body.data());
    out.body = std::move(a.body);
    return Note::kNone;
  }
  return Note::kMainBusy;
}

// ---- Web task

bool Follower::persist() {
  // The key last: without it this board doesn't follow.
  char address[kMaxAddress + 1];
  {
    const Guard g(lock_);
    memcpy(address, job_.address, sizeof(address));
  }
  kv_.erase(kRestartKey);
  kv_.erase(kLostKey);
  hasRestartMark_ = restarted_ = false;
  lostSince_ = 0;
  return kv_.setString(kAddressKey, address) && kv_.setBlob(kKeyKey, key_.bytes, kKeyBytes);
}

uint32_t Follower::pairing() const {
  uint8_t digest[util::kSha256Size];
  util::Sha256 h;
  h.update(reinterpret_cast<const uint8_t*>("proven"), 6);
  h.update(key_.bytes, kKeyBytes);
  h.finish(digest);
  uint32_t v;
  memcpy(&v, digest, sizeof(v));
  return v;
}

void Follower::good() {
  if (!proven_ && on_) {  // one write per pairing; if it fails, only an empty copy after a restart is refused
    proven_ = true;
    kv_.setU32(kProvenKey, pairing());
  }
  everOk_ = true;
  failures_ = 0;
  okMs_ = clock_.monotonicMs();
  if (lostSince_ && kv_.erase(kLostKey)) lostSince_ = 0;
}

// Without a good copy for an hour the time of the last one goes to flash, once, so that a daily restart
// doesn't begin the day anew. While all is well nothing is written.
void Follower::watchContact() {
  if (!on_) return;
  const uint64_t now = clock_.monotonicMs(), ago = now - okMs_;
  const bool synced = clock_.wallClockSynced();
  if (!lostSince_ && ago > kLostAfterMs && synced && (!lostTriedMs_ || now - lostTriedMs_ > kLostAfterMs)) {
    lostTriedMs_ = now;
    const int64_t since = clock_.unixTime() - static_cast<int64_t>(ago / 1000);
    if (kv_.setI64(kLostKey, since)) lostSince_ = since;
  }
  const bool lost = lostSince_ && (!everOk_ || ago > kLostAfterMs);
  stale_.store(ago / 1000 > kStaleS || (lost && synced && clock_.unixTime() - lostSince_ > kStaleS));
}

bool Follower::knownRestart(const uint8_t (&digest)[util::kSha256Size]) const {
  uint8_t mark[util::kSha256Size];
  size_t len = 0;
  return kv_.getBlob(kRestartKey, mark, sizeof(mark), len) && len == sizeof(mark) &&
         memcmp(mark, digest, sizeof(mark)) == 0;
}

bool Follower::tick(IBoard& board) {
  watchContact();
  Result r;
  {
    const Guard g(lock_);
    if (!result_.there) return false;
    r = std::move(result_);
    result_ = Result{};
    if (r.generation != job_.generation) return false;
    // Asked with a revision that this board doesn't have any more.
    if (r.note == Note::kNone && r.head.reply == Reply::kUnchanged &&
        memcmp(r.head.revision, job_.revision, kRevision) != 0) {
      nextMs_ = clock_.monotonicMs();
      return false;
    }
  }
  const Note before = note_;
  bool restart = false;
  Note n = r.note;
  if (r.sealed) {
    memcpy(mainVersion_, r.head.version, sizeof(mainVersion_));
    if (r.head.reply != Reply::kRefused) mainUploaded_ = r.head.flags & ReplyHead::kUploaded;
    if (!on_) {
      // Nothing else has proved that address and key are right.
      if (persist()) {
        on_ = true;
        log_.log(LogLevel::kInfo, kTag, "follows the main blocker (firmware %s) from now on", mainVersion_);
      } else {
        n = Note::kNotSaved;
      }
    }
  }
  if (on_ && n == Note::kNone && r.head.reply == Reply::kData) n = take(board, r, restart);
  if (n == Note::kNone) {
    good();
    const Guard g(lock_);
    memcpy(job_.revision, r.head.revision, kRevision);
  }
  if (n == Note::kNotSaved || n == Note::kMemory) {
    uint32_t pause = kEveryMs;
    for (uint8_t i = 0; i < failures_ && pause < kMaxPauseMs; i++) pause *= 2;
    if (failures_ < 255) failures_++;
    wait(pause < kMaxPauseMs ? pause : kMaxPauseMs);
  } else if (n == Note::kWrongKey) {
    wait(kWrongKeyMs);
  } else if (n == Note::kMainBusy) {
    const uint32_t pause = busy_ < 4 ? kSoonMs << busy_ : kEveryMs;
    if (busy_ < 4) busy_++;
    wait(pause < kEveryMs ? pause : kEveryMs);
  }
  if (n != Note::kMainBusy) busy_ = 0;
  // Meant for this one copy, not for a main board that loses everything next month.
  if (n != Note::kMainBusy && n != Note::kWaitTrial && n != Note::kWaitMain) takeEmpty_ = false;
  note_ = n;
  if (n != before && n != Note::kNone) log_.log(LogLevel::kWarn, kTag, "%s", noteText(n));
  watchContact();
  return restart;
}

Note Follower::take(IBoard& board, const Result& r, bool& restart) {
  if (!board.storageOk()) return Note::kStorage;
  config::Backup in;
  char why[config::kMaxWhy];
  const bool sameVersion = strncmp(r.head.version, version_, kVersionText - 1) == 0;
  config::AppConfig base = board.settings();
  laterToDefaults(base);
  if (!config::parseBackup(r.body.data() + r.textAt, r.textLen, base, in, why, sizeof(why), memory_)) {
    if (in.noMemory) return Note::kMemory;
    log_.log(LogLevel::kWarn, kTag, "copy refused: %s", why);
    return sameVersion ? Note::kBadCopy : Note::kNewerMain;
  }
  if (in.ignoredKeys && !sameVersion) return Note::kNewerMain;
  // A part that isn't there would read as an empty one.
  if (!in.hasSettings || !in.hasBlocklistUrl || !in.hasBlocklistTime || !in.hasBlockRules ||
      !in.hasAllowRules || !in.hasBans || !in.hasNames || !in.hasRewrites || !in.hasProfiles)
    return Note::kBadCopy;

  uint32_t todo;
  {
    Collected own;
    board.collect(own);
    if (own.noMemory) return Note::kMemory;
    adapt(in, board.settings());
    todo = differences(in, own.data);
    if (nothingIn(in) && !nothingIn(own.data) && !proven_ && !takeEmpty_) return Note::kMainEmpty;
  }
  uint8_t digest[util::kSha256Size];
  digestOf(in.settings, digest);
  const bool needsRestart = restartOwed_ || ((todo & partBit(Part::kSettings)) &&
                                             config::requiresRestart(board.settings(), in.settings));
  if (needsRestart) {
    // Before anything is changed: a part of a copy must not wait for the rest.
    if (!board.restartAllowed()) return Note::kWaitTrial;
    if (r.head.uptimeS < kMainYoungS) return Note::kWaitMain;
    // These settings were saved, this board restarted for them, and they are different again: the
    // flash doesn't keep them. Never a second restart for the same.
    if (restarted_ && knownRestart(digest)) return Note::kNotSaved;
  } else if (hasRestartMark_ && !(todo & partBit(Part::kSettings)) && kv_.erase(kRestartKey)) {
    hasRestartMark_ = restarted_ = false;  // they are there: the restart did its work
  }

  if (todo) {
    // Half of a copy is no revision: if the main board goes back to the last one, it must not say
    // "unchanged".
    const Guard g(lock_);
    memset(job_.revision, 0, kRevision);
  }
  uint32_t failed = 0;
  for (size_t i = 0; i < kParts; i++) {
    const auto part = static_cast<Part>(i);
    if (!(todo & partBit(part)) || board.save(part, in)) continue;
    failed |= partBit(part);
    if (part == Part::kSettings) return Note::kNotSaved;  // as with a settings file: nothing after them
  }
  if (todo) {
    changed_ = true;
    changedMs_ = clock_.monotonicMs();
    log_.log(failed ? LogLevel::kError : LogLevel::kInfo, kTag, "copied from the main blocker: parts %02x%s",
             static_cast<unsigned>(todo & ~failed), failed ? ", some could not be saved" : "");
  }
  if (needsRestart) {
    // Not before the settings are saved: a power cut in between must not look like a restart that
    // didn't help. Without the mark no restart, as nothing would stop a second one.
    restart = kv_.setBlob(kRestartKey, digest, sizeof(digest));
    restartOwed_ = !restart;
    if (!restart) return Note::kNotSaved;
    hasRestartMark_ = true;
  }
  return failed ? Note::kNotSaved : Note::kNone;
}

Follower::Status Follower::status() const {
  const uint64_t now = clock_.monotonicMs();
  Status s = {};
  s.address = job_.address;  // only this task writes it
  s.note = note_;
  s.everOk = everOk_;
  s.okAgoS = static_cast<uint32_t>((now - okMs_) / 1000);
  s.changed = changed_;
  s.changedAgoS = static_cast<uint32_t>((now - changedMs_) / 1000);
  s.mainUploaded = mainUploaded_;
  s.mainVersion = mainVersion_;
  const Guard g(lock_);
  s.nextS = asking_ || nextMs_ <= now ? 0 : static_cast<uint32_t>((nextMs_ - now) / 1000);
  return s;
}

}  // namespace follow

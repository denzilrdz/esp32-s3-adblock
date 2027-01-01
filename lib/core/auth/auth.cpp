#include "auth/auth.h"

#include <cstring>

#include "util/bytes.h"

namespace auth {

namespace {

// Stored record: salt(16) | hash(32) | iterations(4, BE)
constexpr size_t kRecordSize = 16 + util::kSha256Size + 4;

char lower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}

bool equalsCi(const char* a, size_t aLen, const char* b) {
  if (strlen(b) != aLen) return false;
  for (size_t i = 0; i < aLen; i++)
    if (lower(a[i]) != lower(b[i])) return false;
  return true;
}

bool readRecord(const hal::IKeyValueStore& kv, uint8_t (&rec)[kRecordSize]) {
  size_t len = 0;
  return kv.getBlob(PasswordStore::kKey, rec, sizeof(rec), len) && len == kRecordSize &&
         util::readU32Be(rec + 16 + util::kSha256Size) == kIterations;
}

}  // namespace

PasswordStore::PasswordStore(hal::IKeyValueStore& kv, hal::IRandom& random, const char* defaultUser,
                             const char* defaultPassword)
    : kv_(kv),
      random_(random),
      user_(defaultUser ? defaultUser : "admin"),
      defaultPassword_(defaultPassword) {
  uint8_t rec[kRecordSize];
  if (readRecord(kv_, rec)) {
    memcpy(salt_, rec, 16);
    memcpy(hash_, rec + 16, util::kSha256Size);
    stored_ = true;
    uint32_t initial = 0;
    initial_ = kv_.getU32(kInitialKey, initial) && initial == 1;
  }
  if (mustChange()) {
    // 12 characters from an unambiguous alphabet (no 0/O/1/l): ~60 bits.
    static const char kAlphabet[] = "23456789abcdefghjkmnpqrstuvwxyz";
    for (int i = 0; i < 12; i++) setupCode_[i] = kAlphabet[random_.next32() % (sizeof(kAlphabet) - 1)];
    setupCode_[12] = 0;
  }
}

const char* PasswordStore::rejectNew(const char* next) {
  const size_t n = strlen(next);
  if (n < kMinPasswordLength) return "new password must be at least 10 characters";
  if (n > kMaxPasswordLength) return "new password is too long (max 64)";
  if (strcmp(next, kPlaceholderPassword) == 0) return "that is the public example password";
  return nullptr;
}

bool PasswordStore::mustChange() const {
  return !stored_ && (!defaultPassword_ || strcmp(defaultPassword_, kPlaceholderPassword) == 0 ||
                      strlen(defaultPassword_) < kMinPasswordLength);
}

void PasswordStore::deriveKey(const char* password, const uint8_t* salt,
                              uint8_t out[util::kSha256Size]) const {
  util::pbkdf2Sha256(reinterpret_cast<const uint8_t*>(password), strlen(password), salt, 16, kIterations, out,
                     util::kSha256Size);
}

void PasswordStore::cacheCredentials(const char* user, const char* password) {
  util::Sha256 s;
  s.update(reinterpret_cast<const uint8_t*>(user), strlen(user));
  s.update(reinterpret_cast<const uint8_t*>(":"), 1);
  s.update(reinterpret_cast<const uint8_t*>(password), strlen(password));
  s.finish(cache_);
  haveCache_ = true;
}

bool PasswordStore::cachedMatch(const char* user, const char* password) const {
  if (!haveCache_) return false;
  uint8_t h[util::kSha256Size];
  util::Sha256 s;
  s.update(reinterpret_cast<const uint8_t*>(user), strlen(user));
  s.update(reinterpret_cast<const uint8_t*>(":"), 1);
  s.update(reinterpret_cast<const uint8_t*>(password), strlen(password));
  s.finish(h);
  return util::constantTimeEqual(h, cache_, sizeof(h));
}

bool PasswordStore::verify(const char* user, const char* password) {
  if (!user || !password || strcmp(user, user_) != 0) return false;
  if (cachedMatch(user, password)) return true;
  bool ok;
  if (stored_) {
    uint8_t h[util::kSha256Size];
    deriveKey(password, salt_, h);
    ok = util::constantTimeEqual(h, hash_, sizeof(h));
  } else {
    // First boot. A strong secrets.h password works; a missing/weak/placeholder one
    // never does (it may be public) - only the serial-console setup code.
    const char* expected = mustChange() ? setupCode_ : defaultPassword_;
    uint8_t a[util::kSha256Size], b[util::kSha256Size];  // compare hashes: constant length
    util::sha256(reinterpret_cast<const uint8_t*>(password), strlen(password), a);
    util::sha256(reinterpret_cast<const uint8_t*>(expected), strlen(expected), b);
    ok = *expected && util::constantTimeEqual(a, b, sizeof(a));
  }
  if (ok) cacheCredentials(user, password);
  return ok;
}

bool PasswordStore::change(const char* current, const char* next, const char** why) {
  if (!current) current = "";
  if (!next) next = "";
  const char* reason = nullptr;
  if (!verify(user_, current))
    reason = "current password is wrong";
  else if (!(reason = rejectNew(next)) && strcmp(next, current) == 0)
    reason = "new password must differ from the current one";
  if (reason) {
    if (why) *why = reason;
    return false;
  }
  // Before the new password is stored: if this fails, the setup page must not be able to
  // replace that one later.
  if (!lockInitial()) {
    if (why) *why = "could not save (NVS error)";
    return false;
  }
  return store(next, why);
}

bool PasswordStore::setInitial(const char* next, const char** why) {
  if (!next) next = "";
  const char* reason = canSetInitial() ? rejectNew(next) : "a dashboard password is already set";
  // The marker first: a power cut in between leaves it without a password (harmless),
  // never a mistyped password that can't be retyped.
  if (!reason && !kv_.setU32(kInitialKey, 1)) reason = "could not save (NVS error)";
  if (reason) {
    if (why) *why = reason;
    return false;
  }
  if (!store(next, why)) return false;
  initial_ = true;
  return true;
}

bool PasswordStore::lockInitial() {
  uint32_t marker = 0;  // the stored one: it can be there without a password (power cut)
  if (kv_.getU32(kInitialKey, marker) && marker != 0 && !kv_.setU32(kInitialKey, 0)) return false;
  initial_ = false;
  return true;
}

uint32_t PasswordStore::storedId(const hal::IKeyValueStore& kv) {
  uint8_t rec[kRecordSize];
  if (!readRecord(kv, rec)) return 0;
  const uint32_t id = util::readU32Be(rec);
  return id ? id : 1;
}

bool PasswordStore::eraseStored(hal::IKeyValueStore& kv) {
  // Overwritten first: only a write proves that the flash follows. NVS forgets a key before it
  // erases it, so after a failed erase it reads as missing until the next start.
  const uint8_t none = 0;
  if (!kv.setBlob(kKey, &none, sizeof(none))) return false;
  kv.erase(kKey);         // what is left otherwise is no password either
  kv.erase(kInitialKey);  // without a password it means nothing
  return true;
}

bool PasswordStore::store(const char* next, const char** why) {
  uint8_t salt[16];
  for (int i = 0; i < 16; i += 4) util::writeU32Be(salt + i, random_.next32());
  uint8_t h[util::kSha256Size];
  deriveKey(next, salt, h);
  uint8_t rec[kRecordSize];
  memcpy(rec, salt, 16);
  memcpy(rec + 16, h, sizeof(h));
  util::writeU32Be(rec + 16 + util::kSha256Size, kIterations);
  if (!kv_.setBlob(kKey, rec, sizeof(rec))) {
    if (why) *why = "could not save (NVS error)";
    return false;
  }
  memcpy(salt_, salt, 16);
  memcpy(hash_, h, sizeof(h));
  stored_ = true;
  haveCache_ = false;  // old credentials must not keep working through the cache
  memset(setupCode_, 0, sizeof(setupCode_));
  return true;
}

LoginGuard::Entry* LoginGuard::find(uint32_t ip, bool create) {
  const uint64_t now = clock_.monotonicMs();
  Entry* victim = nullptr;
  for (Entry& e : entries_) {
    if (e.ip == ip && (e.failures || e.lockedUntil)) return &e;
    if (!locked(e, now) && (!victim || e.lastSeen < victim->lastSeen)) victim = &e;
  }
  if (!victim) return &overflow_;  // all slots locked: newcomers share one entry
  if (!create) return nullptr;
  *victim = Entry{};
  victim->ip = ip;
  return victim;
}

bool LoginGuard::allowed(uint32_t ip) {
  Entry* e = find(ip, false);
  return !e || !locked(*e, clock_.monotonicMs());
}

uint32_t LoginGuard::retryAfterSeconds(uint32_t ip) {
  const uint64_t now = clock_.monotonicMs();
  Entry* e = find(ip, false);
  return (!e || now >= e->lockedUntil) ? 0 : static_cast<uint32_t>((e->lockedUntil - now + 999) / 1000);
}

void LoginGuard::onFailure(uint32_t ip) {
  const uint64_t now = clock_.monotonicMs();
  Entry* e = find(ip, true);
  e->lastSeen = now;
  if (++e->failures < kFreeAttempts) return;
  e->lockMs = e->lockMs ? (e->lockMs * 2 > kMaxLockMs ? kMaxLockMs : e->lockMs * 2) : kBaseLockMs;
  e->lockedUntil = now + e->lockMs;
  e->failures = kFreeAttempts - 1;  // each further failure after the lock extends it
}

void LoginGuard::onSuccess(uint32_t ip) {
  Entry* e = find(ip, false);
  if (e && e != &overflow_) *e = Entry{};
}

bool SessionStore::expired(const Slot& s, uint64_t now) const {
  return now - s.lastUsedMs >= kIdleMs || now - s.createdMs >= kMaxAgeMs;
}

SessionStore::Slot* SessionStore::find(const char* token) {
  if (!token || strlen(token) != kTokenLength) return nullptr;
  const uint64_t now = clock_.monotonicMs();
  Slot* hit = nullptr;
  for (Slot& s : slots_) {
    if (!s.used) continue;
    if (expired(s, now)) {
      s = Slot{};
      continue;
    }
    // Compare every live slot in full so timing doesn't reveal a matching prefix.
    if (util::constantTimeEqual(reinterpret_cast<const uint8_t*>(token),
                                reinterpret_cast<const uint8_t*>(s.token), kTokenLength))
      hit = &s;
  }
  return hit;
}

void SessionStore::create(char out[kTokenLength + 1]) {
  const uint64_t now = clock_.monotonicMs();
  Slot* slot = &slots_[0];
  for (Slot& s : slots_) {
    if (!s.used || expired(s, now)) {
      slot = &s;
      break;
    }
    if (s.lastUsedMs < slot->lastUsedMs) slot = &s;
  }
  static const char kHex[] = "0123456789abcdef";
  for (size_t i = 0; i < kTokenLength; i += 8) {
    uint32_t r = random_.next32();
    for (size_t k = 0; k < 8; k++, r >>= 4) slot->token[i + k] = kHex[r & 0xF];
  }
  slot->token[kTokenLength] = 0;
  slot->used = true;
  slot->createdMs = now;
  slot->lastUsedMs = now;
  memcpy(out, slot->token, kTokenLength + 1);
}

bool SessionStore::valid(const char* token) {
  Slot* s = find(token);
  if (s) s->lastUsedMs = clock_.monotonicMs();
  return s != nullptr;
}

void SessionStore::revoke(const char* token) {
  Slot* s = find(token);
  if (s) *s = Slot{};
}

void SessionStore::revokeAll() {
  for (Slot& s : slots_) s = Slot{};
}

bool cookieValue(const char* header, const char* name, char* out, size_t cap) {
  if (!header || !name || !out || cap == 0) return false;
  const size_t nameLen = strlen(name);
  const char* p = header;
  while (*p) {
    while (*p == ' ' || *p == ';') p++;
    const char* end = strchr(p, ';');
    if (!end) end = p + strlen(p);
    if (static_cast<size_t>(end - p) > nameLen && strncmp(p, name, nameLen) == 0 && p[nameLen] == '=') {
      const char* v = p + nameLen + 1;
      const size_t len = static_cast<size_t>(end - v);
      if (len == 0 || len >= cap) return false;
      memcpy(out, v, len);
      out[len] = 0;
      return true;
    }
    p = end;
  }
  return false;
}

bool hostAllowed(const char* host, const char* deviceIp, const char* hostname) {
  if (!host || !*host) return false;
  size_t len = strlen(host);
  const char* colon = strchr(host, ':');
  if (colon) {  // strip ":port"; the port must be 1-5 digits and nothing else
    const char* p = colon + 1;
    size_t digits = 0;
    while (p[digits] >= '0' && p[digits] <= '9') digits++;
    if (digits == 0 || digits > 5 || p[digits] != 0) return false;
    len = static_cast<size_t>(colon - host);
  }
  if (deviceIp && equalsCi(host, len, deviceIp)) return true;
  if (!hostname || !*hostname) return false;
  if (equalsCi(host, len, hostname)) return true;
  const size_t h = strlen(hostname);
  return len == h + 6 && equalsCi(host, h, hostname) && equalsCi(host + h, 6, ".local");
}

bool originAllowed(const char* origin, const char* referer, const char* deviceIp, const char* hostname) {
  const char* url = (origin && *origin) ? origin : ((referer && *referer) ? referer : nullptr);
  if (!url) return true;
  if (strcmp(url, "null") == 0) return false;  // sandboxed/opaque origin
  const char* p = strstr(url, "://");
  if (!p) return false;
  p += 3;
  char host[128];
  size_t i = 0;
  while (p[i] && p[i] != '/' && p[i] != '?' && p[i] != '#' && i < sizeof(host) - 1) {
    host[i] = p[i];
    i++;
  }
  host[i] = 0;
  if (strchr(host, '@')) return false;  // userinfo tricks
  return hostAllowed(host, deviceIp, hostname);
}

bool urlOrigin(const char* url, char* out, size_t cap) {
  if (!url || !out || cap == 0) return false;
  auto lower = [](char ch) { return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch; };
  auto startsWith = [&](const char* prefix) {
    for (size_t k = 0; prefix[k]; k++)
      if (lower(url[k]) != prefix[k]) return false;
    return true;
  };
  size_t i;
  if (startsWith("https://"))
    i = 8;
  else if (startsWith("http://"))
    i = 7;
  else
    return false;
  size_t hostLen = 0;
  for (; url[i] && url[i] != '/' && url[i] != ':'; i++, hostLen++) {
    const char ch = lower(url[i]);
    if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-')) return false;
  }
  if (hostLen == 0) return false;
  size_t end = i;
  if (url[i] == ':') {
    uint32_t port = 0;
    size_t digits = 0;
    for (i++; url[i] >= '0' && url[i] <= '9'; i++, digits++) {
      port = port * 10 + static_cast<uint32_t>(url[i] - '0');
      if (port > 65535) return false;
    }
    if (digits == 0 || port == 0) return false;
    end = i;
  }
  if (url[end] && url[end] != '/') return false;  // e.g. "host;..." or "host'x"
  if (end + 1 > cap) return false;
  for (size_t k = 0; k < end; k++) out[k] = lower(url[k]);
  out[end] = 0;
  return true;
}

}  // namespace auth

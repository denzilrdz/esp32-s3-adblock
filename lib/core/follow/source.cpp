#include "follow/source.h"

#include <cstdio>
#include <cstring>

#include "util/sha256.h"

namespace follow {

namespace {

constexpr size_t kStored = Source::kMark + kKeyBytes;

bool zero(const uint8_t* p, size_t n) {
  for (size_t i = 0; i < n; i++)
    if (p[i]) return false;
  return true;
}

}  // namespace

Source::Source(hal::IKeyValueStore& kv, hal::IFileSystem& fs, const hal::IClock& clock, hal::IRandom& random,
               hal::IAead& aead, util::Memory memory, const char* version)
    : kv_(kv),
      fs_(fs),
      clock_(clock),
      random_(random),
      aead_(aead),
      memory_(memory),
      version_(version),
      guard_(clock) {}

void Source::begin() {
  uint8_t stored[kStored], mark[kMark];
  size_t len = 0;
  hasKey_ = kv_.getBlob(kKeyKey, stored, sizeof(stored), len) && len == kStored;
  if (!hasKey_) return;
  PairingKey key;
  memcpy(key.bytes, stored + kMark, kKeyBytes);
  keys_ = deriveKeys(key);
  marked_ = readMark(mark) && memcmp(mark, stored, kMark) == 0;
}

bool Source::readMark(uint8_t (&mark)[kMark]) const {
  const auto f = fs_.open(kMarkPath, hal::FileMode::kRead);
  return f && f->size() == kMark && f->read(mark, kMark) == kMark;
}

bool Source::writeMark(const uint8_t (&mark)[kMark]) {
  {
    const auto f = fs_.open(kMarkPath, hal::FileMode::kWrite);
    if (!f || f->write(mark, kMark) != kMark || !f->flush()) return false;
  }
  uint8_t back[kMark];
  return readMark(back) && memcmp(back, mark, kMark) == 0;
}

bool Source::makeKey(char (&text)[kKeyText]) {
  uint8_t stored[kStored], old[kMark];
  const bool hadMark = readMark(old);
  const PairingKey key = follow::makeKey(random_);
  randomBytes(random_, stored, kMark);
  memcpy(stored + kMark, key.bytes, kKeyBytes);
  uint8_t mark[kMark];
  memcpy(mark, stored, kMark);
  // The mark first: a power cut in between leaves the old key without its mark, so this board
  // refuses to answer and says why.
  if (!writeMark(mark) || !kv_.setBlob(kKeyKey, stored, sizeof(stored))) {
    if (hadMark) writeMark(old);
    return false;
  }
  keys_ = deriveKeys(key);
  hasKey_ = marked_ = true;
  hasToken_ = false;
  known_ = false;
  seen_ = Seen{};
  formatKey(key, text);
  return true;
}

bool Source::removeKey() {
  uint8_t stored[kStored];
  size_t len = 0;
  // Overwritten first: only a write proves that the flash follows (auth::PasswordStore::eraseStored()).
  const uint8_t nothing = 0;
  if (kv_.getBlob(kKeyKey, stored, sizeof(stored), len)) {
    if (!kv_.setBlob(kKeyKey, &nothing, 1)) return false;
    kv_.erase(kKeyKey);
  }
  if (fs_.exists(kMarkPath)) fs_.remove(kMarkPath);
  keys_ = {};
  hasKey_ = marked_ = hasToken_ = known_ = false;
  seen_ = Seen{};
  return true;
}

bool Source::holdBack() {
  heldBack_ = false;
  if (!hasKey_ || !marked_) return true;
  // First, so that a power cut in between can't leave a shortened list that counts as complete.
  if (!fs_.remove(kMarkPath) || fs_.exists(kMarkPath)) return false;
  marked_ = false;
  heldBack_ = true;
  return true;
}

void Source::goOn() {
  if (!heldBack_) return;
  heldBack_ = false;
  uint8_t stored[kStored], mark[kMark];
  size_t len = 0;
  if (!kv_.getBlob(kKeyKey, stored, sizeof(stored), len) || len != kStored) return;
  memcpy(mark, stored, kMark);
  marked_ = writeMark(mark);
}

Reason Source::makeCopy(IBoard& board, const Request& r, ReplyHead& head, util::TextBlock& out) {
  if (!board.storageOk()) return Reason::kStorage;
  if (!marked_) return Reason::kReset;
  const uint64_t now = clock_.monotonicMs();
  if (known_ && now - knownAtMs_ < kTrustMs && memcmp(r.revision, revision_, kRevision) == 0) {
    head.reply = Reply::kUnchanged;
    head.flags = flags_;
    memcpy(head.revision, revision_, kRevision);
    return Reason::kNone;
  }
  if (copied_ && now - copiedAtMs_ < kCopyEveryMs) return Reason::kBusy;
  copied_ = true;
  copiedAtMs_ = now;
  known_ = false;
  {
    Collected c;
    board.collect(c);
    const config::Backup& b = c.data;
    if (c.noMemory) return Reason::kMemory;
    if (!b.blockRules || !b.allowRules || !b.bans || !b.names || !b.rewrites || !b.profiles)
      return Reason::kIncomplete;
    char looping[rules::kRewriteTextMax + 3];
    if (b.rewrites->loopingAlias(0, looping, sizeof(looping))) return Reason::kLoop;
    if (nothingIn(b)) head.flags |= ReplyHead::kEmpty;
    if (c.uploaded) head.flags |= ReplyHead::kUploaded;
    out = util::TextBlock(memory_);
    if (!beginReply(out, config::backupTextSize(b))) return Reason::kMemory;
    config::BackupMeta meta;  // no names or dates: the same content is always the same text
    meta.keep = copiedSetting;
    config::writeBackup(b, meta, out);
  }
  if (!out.ok()) return Reason::kMemory;
  const size_t from = kPrefix + kReplyHead;
  if (out.size() - from > config::kMaxBackupBytes) return Reason::kMemory;
  util::sha256(reinterpret_cast<const uint8_t*>(out.data()) + from, out.size() - from, revision_);
  known_ = true;
  knownAtMs_ = clock_.monotonicMs();
  flags_ = head.flags;
  memcpy(head.revision, revision_, kRevision);
  if (memcmp(r.revision, revision_, kRevision) == 0) {
    head.reply = Reply::kUnchanged;
    out.truncate(from);
  } else {
    head.reply = Reply::kData;
  }
  return Reason::kNone;
}

int Source::answer(uint32_t clientIp, const char* hex, size_t len, IBoard& board, util::TextBlock& out) {
  if (otherFormat(hex, len)) return 426;
  Request r;
  // Opened first, whoever sends it: it has a fixed length and costs less than the HTTP around it. Somebody
  // who sends rubbish from the follower's address, or from many, must not lock the follower out.
  if (!hasKey_ || !openRequest(aead_, keys_, hex, len, r)) {
    if (!guard_.allowed(clientIp)) return 429;
    guard_.onFailure(clientIp);
    return 403;
  }
  if (!hasToken_) {
    do randomBytes(random_, token_, kToken);
    while (zero(token_, kToken));
    counter_ = 0;
    hasToken_ = true;
  }
  ReplyHead head;
  snprintf(head.version, sizeof(head.version), "%s", version_);
  head.uptimeS = static_cast<uint32_t>(clock_.monotonicMs() / 1000);
  // Anything else can be a recording of an earlier request: it only gets what the follower needs to
  // ask again.
  if (memcmp(r.token, token_, kToken) == 0 && r.counter > counter_) {
    counter_ = r.counter;
    guard_.onSuccess(clientIp);  // not for a recording, which anybody can send
    head.reason = makeCopy(board, r, head, out);
    if (head.reason != Reason::kNone) head.reply = Reply::kRefused, head.flags = 0;
    seen_.any = true;
    seen_.atMs = clock_.monotonicMs();
    seen_.ip = clientIp;
    memcpy(seen_.version, r.version, sizeof(seen_.version));
    memcpy(seen_.host, r.host, sizeof(seen_.host));
    seen_.upToDate = head.reply == Reply::kUnchanged;
    seen_.refused = head.reason;
  }
  memcpy(head.token, token_, kToken);
  head.counter = counter_;
  if (head.reply != Reply::kData) {
    out = util::TextBlock(memory_);
    if (!beginReply(out, 0)) return 507;
  }
  return sealReply(aead_, keys_, random_, r.challenge, head, out) ? 200 : 507;
}

}  // namespace follow

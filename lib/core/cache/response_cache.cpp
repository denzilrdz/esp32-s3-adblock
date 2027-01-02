#include "cache/response_cache.h"

#include <cstring>

#include "util/bytes.h"

namespace cache {

namespace {

size_t alignUp(size_t n) {
  return (n + 7) & ~static_cast<size_t>(7);
}

// Compare the complete question using only the contiguous bytes available.
bool matchesQuestion(const uint8_t* data, size_t len, const dns::Query& q) {
  const size_t nameEnd = dns::skipName(data, len, dns::kHeaderSize);
  if (nameEnd == 0 || nameEnd > len || len - nameEnd < 4) return false;
  if (!dns::nameEquals(data, len, dns::kHeaderSize, q.qnameWire, q.qnameWireLen)) return false;
  return util::readU16Be(data + nameEnd) == q.qtype && util::readU16Be(data + nameEnd + 2) == q.qclass;
}

}  // namespace

uint32_t ResponseCache::bucketCountFor(uint32_t maxEntries) {
  uint32_t n = 1;
  while (n < maxEntries) n <<= 1;  // load factor <= 1 with chaining
  return n;
}

bool ResponseCache::supported(const CacheConfig& cfg) {
  return cfg.maxEntries <= kNone && cfg.arenaBytes / kBlockSize <= kNone;
}

size_t ResponseCache::requiredBytes(const CacheConfig& cfg) {
  if (!supported(cfg)) return 0;
  const size_t blocks = cfg.arenaBytes / kBlockSize;
  return alignUp(sizeof(Entry) * cfg.maxEntries) + alignUp(sizeof(Index) * bucketCountFor(cfg.maxEntries)) +
         alignUp(sizeof(Index) * blocks) + alignUp(sizeof(Index) * cfg.maxEntries) + blocks * kBlockSize;
}

ResponseCache::ResponseCache(const CacheConfig& cfg, void* memory, const hal::IClock& clock)
    : cfg_(cfg), clock_(clock) {
  if (!supported(cfg) || !memory) {
    // Invalid configurations cannot be represented by the compact indices.
    // Leave an empty cache that always misses, without touching caller memory.
    cfg_.maxEntries = 0;
    bucketCount_ = blockCount_ = 0;
    entries_ = nullptr;
    buckets_ = blockNext_ = expiry_ = nullptr;
    blocks_ = nullptr;
    return;
  }
  auto* p = static_cast<uint8_t*>(memory);
  bucketCount_ = bucketCountFor(cfg.maxEntries);
  blockCount_ = static_cast<uint32_t>(cfg.arenaBytes / kBlockSize);
  entries_ = reinterpret_cast<Entry*>(p);
  p += alignUp(sizeof(Entry) * cfg.maxEntries);
  buckets_ = reinterpret_cast<Index*>(p);
  p += alignUp(sizeof(Index) * bucketCount_);
  blockNext_ = reinterpret_cast<Index*>(p);
  p += alignUp(sizeof(Index) * blockCount_);
  expiry_ = reinterpret_cast<Index*>(p);
  p += alignUp(sizeof(Index) * cfg.maxEntries);
  blocks_ = p;
  clear();
}

void ResponseCache::clear() {
  for (uint32_t i = 0; i < bucketCount_; i++) buckets_[i] = kNone;
  for (uint32_t i = 0; i < cfg_.maxEntries; i++) {
    entries_[i] = Entry{};
    entries_[i].bucketNext = (i + 1 < cfg_.maxEntries) ? i + 1 : kNone;
  }
  freeEntry_ = cfg_.maxEntries ? 0 : kNone;
  for (uint32_t i = 0; i < blockCount_; i++) blockNext_[i] = (i + 1 < blockCount_) ? i + 1 : kNone;
  freeBlock_ = blockCount_ ? 0 : kNone;
  lruHead_ = lruTail_ = kNone;
  stats_.entries = 0;
  stats_.freeBlocks = blockCount_;
}

CacheStats ResponseCache::stats() const {
  return stats_;
}

uint32_t ResponseCache::keyHash(const dns::Query& q) {
  uint32_t h = 2166136261u;  // FNV-1a 32 over (wire name, type, class, DO)
  auto mix = [&h](uint8_t b) { h = (h ^ b) * 16777619u; };
  for (uint8_t i = 0; i < q.qnameWireLen; i++) mix(q.qnameWire[i]);
  mix(static_cast<uint8_t>(q.qtype >> 8));
  mix(static_cast<uint8_t>(q.qtype));
  mix(static_cast<uint8_t>(q.qclass >> 8));
  mix(static_cast<uint8_t>(q.qclass));
  mix(q.edns.dnssecOk ? 1 : 0);
  return h;
}

bool ResponseCache::keyMatches(const Entry& e, const dns::Query& q) const {
  if ((e.dnssecOk != 0) != q.edns.dnssecOk || e.firstBlock == kNone) return false;
  // Most DNS questions (even in large answers) fit in the first payload block.
  // Read it in place instead of copying up to 271 bytes before the actual hit.
  const uint8_t* first = blocks_ + static_cast<size_t>(e.firstBlock) * kBlockSize;
  const size_t firstLen = e.len < kBlockSize ? e.len : kBlockSize;
  if (matchesQuestion(first, firstLen, q)) return true;
  if (firstLen == e.len) return false;
  // A long question or compression pointer may require later blocks. Preserve the
  // existing bounded comparison, including the complete name, type, class and DO.
  return keyMatchesSpanning(e, q);
}

bool ResponseCache::keyMatchesSpanning(const Entry& e, const dns::Query& q) const {
  uint8_t head[dns::kHeaderSize + dns::kMaxNameWire + 4];
  const size_t n = e.len < sizeof(head) ? e.len : sizeof(head);
  size_t copied = 0;
  for (uint32_t b = e.firstBlock; b != kNone && copied < n; b = blockNext_[b]) {
    const size_t chunk = n - copied < kBlockSize ? n - copied : kBlockSize;
    memcpy(head + copied, blocks_ + static_cast<size_t>(b) * kBlockSize, chunk);
    copied += chunk;
  }
  return matchesQuestion(head, copied, q);
}

uint32_t ResponseCache::find(const dns::Query& q, uint32_t hash) const {
  for (uint32_t i = buckets_[hash & (bucketCount_ - 1)]; i != kNone; i = entries_[i].bucketNext)
    if (entries_[i].hash == hash && keyMatches(entries_[i], q)) return i;
  return kNone;
}

void ResponseCache::lruUnlink(uint32_t idx) {
  Entry& e = entries_[idx];
  if (e.lruPrev != kNone)
    entries_[e.lruPrev].lruNext = e.lruNext;
  else
    lruHead_ = e.lruNext;
  if (e.lruNext != kNone)
    entries_[e.lruNext].lruPrev = e.lruPrev;
  else
    lruTail_ = e.lruPrev;
  e.lruPrev = e.lruNext = kNone;
}

void ResponseCache::lruPushFront(uint32_t idx) {
  Entry& e = entries_[idx];
  e.lruPrev = kNone;
  e.lruNext = lruHead_;
  if (lruHead_ != kNone) entries_[lruHead_].lruPrev = idx;
  lruHead_ = idx;
  if (lruTail_ == kNone) lruTail_ = idx;
}

void ResponseCache::heapPut(uint32_t pos, Index idx) {
  expiry_[pos] = idx;
  entries_[idx].heapPos = static_cast<Index>(pos);
}

void ResponseCache::heapSift(uint32_t pos, Index idx) {
  const uint64_t key = entries_[idx].expiresMs();
  while (pos > 0) {
    const uint32_t parent = (pos - 1) / 2;
    if (entries_[expiry_[parent]].expiresMs() <= key) break;
    heapPut(pos, expiry_[parent]);
    pos = parent;
  }
  while (true) {
    uint32_t child = 2 * pos + 1;
    if (child >= stats_.entries) break;
    if (child + 1 < stats_.entries &&
        entries_[expiry_[child + 1]].expiresMs() < entries_[expiry_[child]].expiresMs())
      child++;
    if (entries_[expiry_[child]].expiresMs() >= key) break;
    heapPut(pos, expiry_[child]);
    pos = child;
  }
  heapPut(pos, idx);
}

// The last one takes the free place. Called with stats_.entries already without the removed one.
void ResponseCache::heapRemove(uint32_t pos) {
  if (pos != stats_.entries) heapSift(pos, expiry_[stats_.entries]);
}

void ResponseCache::remove(uint32_t idx) {
  Entry& e = entries_[idx];
  // Unlink from its bucket chain.
  Index* link = &buckets_[e.hash & (bucketCount_ - 1)];
  while (*link != kNone && *link != idx) link = &entries_[*link].bucketNext;
  if (*link == idx) *link = e.bucketNext;
  lruUnlink(idx);
  // Return payload blocks to the free list.
  uint32_t b = e.firstBlock;
  while (b != kNone) {
    uint32_t next = blockNext_[b];
    blockNext_[b] = freeBlock_;
    freeBlock_ = b;
    stats_.freeBlocks++;
    b = next;
  }
  stats_.entries--;
  heapRemove(e.heapPos);
  e = Entry{};
  e.bucketNext = freeEntry_;
  freeEntry_ = idx;
}

bool ResponseCache::evictOne(uint64_t now, uint32_t keep) {
  if (stats_.entries <= (keep == kNone ? 0u : 1u)) return false;
  uint32_t first = expiry_[0];
  if (first == keep) {  // then the next to expire is one of the two below it
    first = expiry_[1];
    if (stats_.entries > 2 && entries_[expiry_[2]].expiresMs() < entries_[first].expiresMs())
      first = expiry_[2];
  }
  const uint32_t last = lruTail_ == keep ? entries_[lruTail_].lruPrev : lruTail_;
  remove(now >= entries_[first].expiresMs() ? first : last);
  stats_.evictions++;
  return true;
}

uint32_t ResponseCache::ttlFor(const dns::ResponseInfo& info, bool& cacheable) const {
  cacheable = false;
  if (info.flags & dns::flag::kTc) return 0;
  const bool nodata = info.rcode == static_cast<uint16_t>(dns::Rcode::kNoError) && info.an == 0;
  const bool nxdomain = info.rcode == static_cast<uint16_t>(dns::Rcode::kNxDomain);
  uint32_t ttl;
  if (nodata || nxdomain) {
    ttl = info.hasSoa ? info.negativeTtl : cfg_.noSoaNegativeTtl;
    if (ttl > cfg_.maxNegativeTtl) ttl = cfg_.maxNegativeTtl;
  } else if (info.rcode == static_cast<uint16_t>(dns::Rcode::kNoError)) {
    ttl = info.minTtl;
    if (ttl < cfg_.minTtl) ttl = cfg_.minTtl;
    if (ttl > cfg_.maxTtl) ttl = cfg_.maxTtl;
  } else {
    return 0;  // SERVFAIL, REFUSED, ...: never cached
  }
  cacheable = ttl > 0;
  return ttl;
}

bool ResponseCache::insert(const dns::Query& q, const uint8_t* answer, size_t len,
                           const dns::ResponseInfo& info, const KeyHash* key) {
  if (!q.hasQuestion || !bucketCount_ || len < dns::kHeaderSize || info.hasOpt) return false;
  // CD=1 (checking disabled): the upstream didn't validate, so this may be data a
  // validating resolver refuses. Never serve it to other clients (RFC 6840 §5.9).
  if (q.cd()) return false;
  // Defence in depth against poisoning: only store an answer whose own question is
  // exactly the query it is filed under (the forwarder already checks this too).
  if (!dns::responseMatches(answer, len, util::readU16Be(answer), q)) return false;
  bool cacheable;
  const uint32_t ttl = ttlFor(info, cacheable);
  const bool holdsNow =
      !(info.flags & dns::flag::kTc) && (info.rcode == static_cast<uint16_t>(dns::Rcode::kNoError) ||
                                         info.rcode == static_cast<uint16_t>(dns::Rcode::kNxDomain));
  if (!holdsNow) return false;

  const uint32_t hash = key && key->valid_ ? key->value_ : keyHash(q);
  const uint32_t existing = find(q, hash);
  if (!cacheable && existing != kNone) remove(existing);
  const uint32_t need = blocksFor(len);
  if (!cacheable || len > cfg_.maxPayload || len > UINT16_MAX || need > blockCount_) return false;
  const uint64_t now = clock_.monotonicMs();
  // The one it replaces goes when there is room: an old answer is better than none.
  const uint32_t own = existing == kNone ? 0 : blocksFor(entries_[existing].len);
  for (int n = 0; (freeEntry_ == kNone && existing == kNone) || stats_.freeBlocks + own < need; n++)
    if (n == kMaxEvictions || !evictOne(now, existing)) return false;
  if (existing != kNone) remove(existing);

  const uint32_t idx = freeEntry_;
  Entry& e = entries_[idx];
  freeEntry_ = e.bucketNext;

  // Copy the payload into a chain of blocks.
  uint32_t first = kNone, prev = kNone;
  size_t copied = 0;
  for (uint32_t i = 0; i < need; i++) {
    const uint32_t b = freeBlock_;
    freeBlock_ = blockNext_[b];
    stats_.freeBlocks--;
    blockNext_[b] = kNone;
    const size_t chunk = len - copied < kBlockSize ? len - copied : kBlockSize;
    memcpy(blocks_ + static_cast<size_t>(b) * kBlockSize, answer + copied, chunk);
    copied += chunk;
    if (prev == kNone)
      first = b;
    else
      blockNext_[prev] = b;
    prev = b;
  }

  e.insertedMs = now;
  e.ttlSec = ttl;
  e.hash = hash;
  e.firstBlock = first;
  e.len = static_cast<uint16_t>(len);
  e.dnssecOk = q.edns.dnssecOk ? 1 : 0;
  e.bucketNext = buckets_[hash & (bucketCount_ - 1)];
  buckets_[hash & (bucketCount_ - 1)] = idx;
  e.lruPrev = e.lruNext = kNone;
  lruPushFront(idx);
  stats_.entries++;
  heapSift(stats_.entries - 1, static_cast<Index>(idx));
  stats_.inserts++;
  return true;
}

void ResponseCache::copyOut(const Entry& e, uint8_t* out) const {
  size_t copied = 0;
  for (uint32_t b = e.firstBlock; b != kNone && copied < e.len; b = blockNext_[b]) {
    const size_t chunk = e.len - copied < kBlockSize ? e.len - copied : kBlockSize;
    memcpy(out + copied, blocks_ + static_cast<size_t>(b) * kBlockSize, chunk);
    copied += chunk;
  }
}

// 0 if it has expired.
size_t ResponseCache::copyFresh(const Entry& e, uint64_t now, uint8_t* out) const {
  if (now >= e.expiresMs()) return 0;
  copyOut(e, out);
  const uint32_t age = static_cast<uint32_t>((now - e.insertedMs) / 1000);
  // Ageing cannot fail for answers that passed inspectResponse.
  return !age || dns::ageTtls(out, e.len, age) ? e.len : 0;
}

size_t ResponseCache::lookup(const dns::Query& q, uint8_t* out, size_t cap, KeyHash* key) {
  if (key) *key = KeyHash{};
  if (!q.hasQuestion || !bucketCount_) return 0;
  const uint32_t hash = keyHash(q);
  if (key) {
    key->value_ = hash;
    key->valid_ = true;
  }
  const uint32_t idx = find(q, hash);
  if (idx == kNone) {
    stats_.misses++;
    return 0;
  }
  const Entry& e = entries_[idx];
  const size_t n = e.len <= cap ? copyFresh(e, clock_.monotonicMs(), out) : 0;
  if (!n) {
    stats_.misses++;  // an expired one stays for lookupStale(), and is the first to be evicted
    return 0;
  }
  // The most recently used entry is already at the front. Avoid touching the
  // PSRAM links on consecutive requests for the same name.
  if (idx != lruHead_) {
    lruUnlink(idx);
    lruPushFront(idx);
  }
  stats_.hits++;
  return n;
}

size_t ResponseCache::peek(const dns::Query& q, uint8_t* out, size_t cap) const {
  if (!q.hasQuestion || !bucketCount_) return 0;
  const uint32_t idx = find(q, keyHash(q));
  if (idx == kNone) return 0;
  const Entry& e = entries_[idx];
  return e.len <= cap ? copyFresh(e, clock_.monotonicMs(), out) : 0;
}

size_t ResponseCache::lookupStale(const dns::Query& q, uint8_t* out, size_t cap, bool& stale,
                                  const KeyHash* key) const {
  stale = false;
  if (!q.hasQuestion || !bucketCount_) return 0;
  const uint32_t idx = find(q, key && key->valid_ ? key->value_ : keyHash(q));
  if (idx == kNone || entries_[idx].len > cap) return 0;
  const Entry& e = entries_[idx];
  const uint64_t now = clock_.monotonicMs();
  if (now < e.expiresMs()) return copyFresh(e, now, out);
  if (now - e.expiresMs() >= static_cast<uint64_t>(cfg_.maxStaleSec) * 1000) return 0;
  copyOut(e, out);
  if (!dns::setTtls(out, e.len, kStaleTtl)) return 0;
  stale = true;
  return e.len;
}

}  // namespace cache

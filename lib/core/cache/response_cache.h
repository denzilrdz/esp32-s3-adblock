#pragma once
// TTL-respecting LRU cache of upstream DNS answers.
//
// An expired answer is never a hit, but it stays for maxStaleSec more: lookupStale() gives it out
// while no upstream can be reached (RFC 8767, ARCHITECTURE.md §7.4). Expired answers never cost a
// fresh one its place: they are always evicted first, the longest expired one before the others.
//
// All memory comes from one caller-provided region (PSRAM on the device), carved into
// an entry pool, hash buckets and a slab of fixed-size payload blocks. Nothing is
// allocated after construction, so the DNS hot path never calls malloc.
//
// Not thread-safe: the owning task serialises access (see src/tasks/).

#include <cstddef>
#include <cstdint>

#include "dns/message.h"
#include "hal/clock.h"

namespace cache {

struct CacheConfig {
  uint32_t maxEntries = 16384;
  size_t arenaBytes = 2 * 1024 * 1024;  // payload slab
  uint32_t minTtl = 0;                  // clamp for positive answers (seconds)
  uint32_t maxTtl = 86400;
  uint32_t maxNegativeTtl = 10800;  // RFC 2308 suggests <= 3 h
  uint32_t noSoaNegativeTtl = 30;   // NXDOMAIN/NODATA without an SOA
  uint32_t maxStaleSec = 86400;     // how long an expired answer stays usable for lookupStale()
  size_t maxPayload = 4096;         // larger answers are not cached
};

struct CacheStats {
  uint64_t hits = 0;
  uint64_t misses = 0;
  uint64_t inserts = 0;
  uint64_t evictions = 0;
  uint32_t entries = 0;  // expired ones too
  uint32_t freeBlocks = 0;
};

class ResponseCache {
 public:
  static constexpr size_t kBlockSize = 128;
  // For one answer. The caller holds a lock that the DNS tasks wait for, and each one costs a walk
  // through expiry_ in PSRAM. Enough for 1 KB in a cache full of small answers; a larger answer may
  // not be stored the first time, but what was freed for it stays free for the next.
  static constexpr int kMaxEvictions = 8;
  static constexpr uint32_t kStaleTtl = 30;  // of every record in an old answer (RFC 8767 §4)

  // Bytes of memory the constructor needs (8-byte aligned region), or zero if the
  // entry or payload block count exceeds 65,535. Such a cache is disabled.
  static size_t requiredBytes(const CacheConfig& cfg);

  ResponseCache(const CacheConfig& cfg, void* memory, const hal::IClock& clock);
  ResponseCache(const ResponseCache&) = delete;
  ResponseCache& operator=(const ResponseCache&) = delete;

  // Opaque hash from a lookup, carried with that exact query until insertion.
  // A default/invalid hash falls back to computing the key normally.
  class KeyHash {
   public:
    KeyHash() = default;

   private:
    friend class ResponseCache;
    uint32_t value_ = 0;
    bool valid_ = false;
  };

  // Stores an upstream answer for `q`. `answer` must already have its OPT stripped and
  // `info` must come from dns::inspectResponse on it. Returns false if the answer is
  // not cacheable (SERVFAIL, TC, TTL 0, too big) or it would take more than kMaxEvictions. An answer that
  // can't be stored but says what holds now (TTL 0, too big) still removes the older one for `q`;
  // an error (SERVFAIL, REFUSED) leaves it (RFC 8767 §4).
  bool insert(const dns::Query& q, const uint8_t* answer, size_t len, const dns::ResponseInfo& info,
              const KeyHash* key = nullptr);

  // On a hit, copies the answer into `out` with every TTL reduced by its age and
  // returns its length. Returns 0 on a miss; an expired entry is one.
  // If supplied, key receives the hash for this lookup (even on a miss).
  size_t lookup(const dns::Query& q, uint8_t* out, size_t cap, KeyHash* key = nullptr);

  // The same without a trace: it counts nothing, drops nothing and leaves the order as it is.
  size_t peek(const dns::Query& q, uint8_t* out, size_t cap) const;

  // Only for when no upstream answers: the last answer known for `q`, without a trace like peek().
  // `stale`: it has expired (by maxStaleSec at most), and all its TTLs are kStaleTtl. Otherwise another
  // lookup has renewed it meanwhile, and it is an ordinary fresh one.
  size_t lookupStale(const dns::Query& q, uint8_t* out, size_t cap, bool& stale,
                     const KeyHash* key = nullptr) const;

  void clear();
  CacheStats stats() const;

 private:
  using Index = uint16_t;
  static constexpr Index kNone = 0xFFFFu;

  struct Entry {
    uint64_t insertedMs;
    uint32_t ttlSec;
    uint32_t hash;
    Index bucketNext;  // also the free-list link
    Index lruPrev;
    Index lruNext;
    Index firstBlock;
    Index heapPos;
    uint16_t len;
    uint8_t dnssecOk;

    uint64_t expiresMs() const { return insertedMs + static_cast<uint64_t>(ttlSec) * 1000; }
  };

  static_assert(sizeof(Entry) == 32, "cache entries must stay compact");
  static bool supported(const CacheConfig& cfg);
  static uint32_t keyHash(const dns::Query& q);
  static uint32_t bucketCountFor(uint32_t maxEntries);
  uint32_t blocksFor(size_t len) const { return static_cast<uint32_t>((len + kBlockSize - 1) / kBlockSize); }

  uint32_t find(const dns::Query& q, uint32_t hash) const;
  bool keyMatches(const Entry& e, const dns::Query& q) const;
  bool keyMatchesSpanning(const Entry& e, const dns::Query& q) const;
  void copyOut(const Entry& e, uint8_t* out) const;
  void remove(uint32_t idx);
  void lruUnlink(uint32_t idx);
  void lruPushFront(uint32_t idx);
  // expiry_ is a binary heap of entry numbers, the one that expires (or expired) first on top.
  void heapPut(uint32_t pos, Index idx);
  void heapSift(uint32_t pos, Index idx);  // puts idx at pos, or up or down from there
  void heapRemove(uint32_t pos);
  bool evictOne(uint64_t now, uint32_t keep);
  size_t copyFresh(const Entry& e, uint64_t now, uint8_t* out) const;
  uint32_t ttlFor(const dns::ResponseInfo& info, bool& cacheable) const;

  CacheConfig cfg_;
  const hal::IClock& clock_;
  Entry* entries_;
  Index* buckets_;
  Index* blockNext_;
  Index* expiry_;
  uint8_t* blocks_;
  uint32_t bucketCount_;
  uint32_t blockCount_;
  Index freeEntry_ = kNone;
  Index freeBlock_ = kNone;
  Index lruHead_ = kNone;
  Index lruTail_ = kNone;
  CacheStats stats_;
};

}  // namespace cache

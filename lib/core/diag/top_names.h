#pragma once
// The names seen most often, in fixed memory and with bounded work per name.
//
// While no more than kNames different names came, every count is exact. After that a new name
// takes the place of another one and counts from 1: the less frequent of two that are picked at
// random below the first kRanked. So for any names whatsoever:
//   - a count is never too high. It is too low by what came before the name got its place for
//     the last time;
//   - a name among the first kRanked loses its place only to names that came more often since
//     they have theirs. A name that comes only once can't push one out.
// The usual method (Space-Saving) lets a new name go on from the smallest count. That finds
// frequent names in ordinary traffic just as well, but a flood of made-up names then drives
// all counts up, and out go the real ones.
//
// The ranking is an array sorted by count. A name's count grows by one, so its new place is
// the first one of those with its old count: a binary search and one swap. Behind the first
// kRanked it isn't sorted, but nothing there is above them.
//
// Not thread-safe: diag::History holds its lock around every call.

#include <cstddef>
#include <cstdint>

#include "dns/name.h"

namespace diag {

class TopNames {
 public:
  static constexpr size_t kNames = 256;
  static constexpr size_t kRanked = 64;
  static constexpr size_t kAskers = 4;  // clients counted per name. A new one goes on
                                        // from the smallest count (Space-Saving)

  struct Entry {
    uint32_t count = 0;
    uint32_t client = 0;  // who asked most, as far as known; 0 = unknown
    uint8_t len = 0;
    char name[dns::kMaxNameText + 1] = {0};
  };

  // Plain memory without constructors, for the owner's buffer. clear() before the first use.
  struct Table;
  static size_t tableBytes();

  // `seed` differs from boot to boot, so that nobody can prepare names that share a chain or
  // know which name goes next.
  TopNames(Table* table, uint32_t seed) : t_(table), seed_(seed), random_(seed | 1) {}

  uint32_t hash(const char* name, size_t len) const;  // may run outside the owner's lock

  // One more lookup of `name` (`hash` = hash(name)), from `client` (0 = not to be kept).
  void add(const char* name, size_t len, uint32_t hash, uint32_t client);

  void changeClient(uint32_t from, uint32_t to);  // what `from` asked was asked by `to`

  size_t size() const;
  void top(size_t rank, Entry& out) const;  // rank < size(); the first kRanked are in order

  void clear();                  // forgets all names; they stay in memory until wipe()
  void wipeUnused(size_t slot);  // overwrites one slot (< kNames) if no name uses it

 private:
  struct Item;
  size_t find(const char* name, size_t len, uint32_t hash, size_t& chain) const;
  void unlink(size_t item);
  void raise(size_t item);
  size_t victim();

  Table* t_;
  uint32_t seed_;
  uint32_t random_;  // xorshift32, never 0
};

}  // namespace diag

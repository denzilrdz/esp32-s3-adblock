#pragma once
// The names seen most often, in fixed memory and with bounded work per name: Space-Saving
// (Metwally et al., 2005) with kNames counters.
//
// A name that isn't among them takes the place of the one with the smallest count and goes on
// from that count. So for N names added:
//   - while no more than kNames different names came, every count is exact;
//   - after that a count is never too low, and too high by at most N / kNames;
//   - every name that came more than N / kNames times is in the table.
//
// The ranking is an array sorted by count. A name's count grows by one, so its new place is
// the first one of those with its old count: a binary search and one swap.
//
// Not thread-safe: diag::History holds its lock around every call.

#include <cstddef>
#include <cstdint>

#include "dns/name.h"

namespace diag {

class TopNames {
 public:
  static constexpr size_t kNames = 512;
  static constexpr size_t kAskers = 4;  // clients counted per name, the same method in small

  struct Entry {
    uint32_t count = 0;
    uint32_t client = 0;  // who asked most, as far as known; 0 = unknown
    uint8_t len = 0;
    char name[dns::kMaxNameText + 1] = {0};
  };

  // Plain memory without constructors, for the owner's buffer. clear() before the first use.
  struct Table;
  static size_t tableBytes();

  // `seed` differs from boot to boot, so that nobody can prepare names that share a chain.
  TopNames(Table* table, uint32_t seed) : t_(table), seed_(seed) {}

  uint32_t hash(const char* name, size_t len) const;  // may run outside the owner's lock

  // One more lookup of `name` (`hash` = hash(name)), from `client` (0 = not to be kept).
  void add(const char* name, size_t len, uint32_t hash, uint32_t client);

  size_t size() const;
  void top(size_t rank, Entry& out) const;  // rank < size(), 0 = the most often

  void clear();                  // forgets all names; they stay in memory until wipe()
  void wipeUnused(size_t slot);  // overwrites one slot (< kNames) if no name uses it

 private:
  struct Item;
  size_t find(const char* name, size_t len, uint32_t hash, size_t& chain) const;
  void unlink(size_t item);
  void raise(size_t item);

  Table* t_;
  uint32_t seed_;
};

}  // namespace diag

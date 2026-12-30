#include "diag/top_names.h"

#include <algorithm>
#include <cstring>
#include <type_traits>
#include <utility>

namespace diag {

namespace {

constexpr size_t kChains = 512;
constexpr uint16_t kNone = 0xFFFF;
// More names than this in one chain are not kept, so that a search stays short whatever
// somebody asks for. By chance alone (256 names in 512 chains) that is about one table in
// 600,000.
constexpr size_t kMaxChain = 8;

}  // namespace

struct TopNames::Item {
  uint32_t hash;
  uint32_t askers[kAskers];  // clients, 0 = free
  uint32_t asked[kAskers];
  uint16_t rank;  // its place in Table::ranks
  uint16_t next;  // in its chain
  uint8_t len;
  char name[dns::kMaxNameText];
};

struct TopNames::Table {
  struct Rank {
    uint32_t count;
    uint16_t item;
  };
  uint32_t size;
  uint16_t chains[kChains];  // first item
  Rank ranks[kNames];        // [0, size) in use; the first kRanked sorted, highest count first
  Item items[kNames];        // [0, size) in use
};

size_t TopNames::tableBytes() {
  static_assert(std::is_trivially_copyable_v<Table>, "used without a constructor");
  return sizeof(Table);
}

uint32_t TopNames::hash(const char* name, size_t len) const {
  uint32_t h = 2166136261u ^ seed_;  // FNV-1a
  for (size_t i = 0; i < len; i++) h = (h ^ static_cast<uint8_t>(name[i])) * 16777619u;
  return h ^ (h >> 16);
}

size_t TopNames::size() const {
  return t_->size;
}

void TopNames::clear() {
  t_->size = 0;
  memset(t_->chains, 0xFF, sizeof(t_->chains));
}

void TopNames::wipeUnused(size_t slot) {
  if (slot >= t_->size) memset(&t_->items[slot], 0, sizeof(Item));
}

size_t TopNames::find(const char* name, size_t len, uint32_t hash, size_t& chain) const {
  chain = 0;
  for (uint16_t i = t_->chains[hash % kChains]; i != kNone; i = t_->items[i].next) {
    const Item& it = t_->items[i];
    if (it.hash == hash && it.len == len && memcmp(it.name, name, len) == 0) return i;
    chain++;
  }
  return kNone;
}

void TopNames::unlink(size_t item) {
  uint16_t* at = &t_->chains[t_->items[item].hash % kChains];
  while (*at != item) at = &t_->items[*at].next;
  *at = t_->items[item].next;
}

// Counts one more for `item` and keeps the ranking sorted.
void TopNames::raise(size_t item) {
  Table::Rank* r = t_->ranks;
  const size_t from = t_->items[item].rank;
  const uint32_t count = r[from].count;
  // The first place with this count, or `from` if all that are sorted have more.
  size_t lo = 0, hi = std::min(from, kRanked);
  while (lo < hi) {
    const size_t mid = (lo + hi) / 2;
    if (r[mid].count > count)
      lo = mid + 1;
    else
      hi = mid;
  }
  if (lo == kRanked) lo = from;
  if (lo != from) {
    std::swap(r[lo], r[from]);
    t_->items[r[from].item].rank = static_cast<uint16_t>(from);
    t_->items[item].rank = static_cast<uint16_t>(lo);
  }
  r[lo].count = count + 1;
}

// The place in the ranking that a new name gets when all are taken: of two random ones behind
// the first kRanked, the one with the lower count. With one draw a name that becomes popular
// late is thrown out again and again before it gets into the first kRanked; the lowest count of
// all would always hit the newest names.
size_t TopNames::victim() {
  random_ ^= random_ << 13;
  random_ ^= random_ >> 17;
  random_ ^= random_ << 5;
  const size_t a = kRanked + (random_ & 0xFFFF) % (kNames - kRanked);
  const size_t b = kRanked + (random_ >> 16) % (kNames - kRanked);
  return t_->ranks[b].count < t_->ranks[a].count ? b : a;
}

void TopNames::add(const char* name, size_t len, uint32_t hash, uint32_t client) {
  if (len > dns::kMaxNameText) len = dns::kMaxNameText;
  size_t chain;
  size_t i = find(name, len, hash, chain);
  if (i == kNone) {
    if (chain >= kMaxChain) return;
    if (t_->size < kNames) {
      i = t_->size;
      t_->ranks[i] = {0, static_cast<uint16_t>(i)};
      t_->items[i].rank = static_cast<uint16_t>(i);
      t_->size++;
    } else {
      Table::Rank& r = t_->ranks[victim()];
      r.count = 0;
      i = r.item;
      unlink(i);
    }
    Item& it = t_->items[i];
    it.hash = hash;
    it.len = static_cast<uint8_t>(len);
    memcpy(it.name, name, len);
    memset(it.askers, 0, sizeof(it.askers));
    memset(it.asked, 0, sizeof(it.asked));
    it.next = t_->chains[hash % kChains];
    t_->chains[hash % kChains] = static_cast<uint16_t>(i);
  }
  raise(i);
  if (!client) return;
  Item& it = t_->items[i];
  size_t slot = 0;
  for (size_t k = 0; k < kAskers; k++) {
    if (it.askers[k] == client) {
      slot = k;
      break;
    }
    if (it.asked[k] < it.asked[slot]) slot = k;  // a free one has 0
  }
  it.askers[slot] = client;
  it.asked[slot]++;
}

void TopNames::changeClient(uint32_t from, uint32_t to) {
  for (size_t i = 0; i < t_->size; i++) {
    Item& it = t_->items[i];
    size_t a = kAskers, b = kAskers;
    for (size_t k = 0; k < kAskers; k++) {
      if (it.askers[k] == from) a = k;
      if (it.askers[k] == to) b = k;
    }
    if (a == kAskers) continue;
    if (b == kAskers) {
      it.askers[a] = to;
    } else {
      it.asked[b] += it.asked[a];
      it.askers[a] = it.asked[a] = 0;
    }
  }
}

void TopNames::top(size_t rank, Entry& out) const {
  const Table::Rank& r = t_->ranks[rank];
  const Item& it = t_->items[r.item];
  out.count = r.count;
  out.len = it.len;
  memcpy(out.name, it.name, it.len);
  out.name[it.len] = 0;
  size_t best = 0;
  for (size_t k = 1; k < kAskers; k++)
    if (it.asked[k] > it.asked[best]) best = k;
  out.client = it.askers[best];
}

}  // namespace diag

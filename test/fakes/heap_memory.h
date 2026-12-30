#pragma once
// util::Memory for tests: the normal heap, with a count of what is in use and a way to run
// out of it.

#include <cstdint>
#include <cstdlib>
#include <map>
#include <string>

#include "util/block.h"

struct HeapMemory {
  static inline std::map<void*, size_t> live;
  static inline size_t used = 0, peak = 0;
  static inline size_t limit = SIZE_MAX;  // bytes in use at once
  static inline int allocs = 0;

  static void reset() {
    limit = SIZE_MAX;
    peak = used;
    allocs = 0;
  }
  static util::Memory get() { return {alloc, release}; }

 private:
  static void* alloc(size_t n) {
    allocs++;
    if (n > limit || used > limit - n) return nullptr;
    void* p = malloc(n);
    live[p] = n;
    used += n;
    if (used > peak) peak = used;
    return p;
  }
  static void release(void* p) {
    used -= live[p];
    live.erase(p);
    free(p);
  }
};

inline std::string str(const util::TextBlock& t) {
  return std::string(t.data() ? t.data() : "", t.size());
}

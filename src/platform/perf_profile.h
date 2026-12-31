#pragma once
// Opt-in serial profiling. Release builds have no counters, timers or heap probes.
#ifdef ADBLOCK_PROFILE
#include <esp_heap_caps.h>
#include <esp_timer.h>

#include <atomic>
#include <cstdio>
#include <cstddef>
#include <cstdint>

namespace platform {
namespace perf {

void writeLine(const char* line, int n, size_t capacity);

class Sample {
 public:
  Sample(const char* label, std::atomic<uint32_t>& counter) : label_(label) {
    active_ = (counter.fetch_add(1, std::memory_order_relaxed) & 1023u) == 0;
    if (active_) start_ = esp_timer_get_time();
  }
  ~Sample() { finish(); }
  void finish() {
    if (!active_) return;
    active_ = false;
    const auto elapsed = static_cast<unsigned long long>(esp_timer_get_time() - start_);
    char line[96];
    const int n = snprintf(line, sizeof(line), "[perf] %s us=%llu\r\n", label_, elapsed);
    writeLine(line, n, sizeof(line));
  }

 private:
  const char* label_;
  int64_t start_ = 0;
  bool active_ = false;
};

// Heap snapshots around TLS stages, including largest contiguous free block and
// boot lifetime low-water mark. Global heap readings also include concurrent tasks.
class HeapStage {
 public:
  explicit HeapStage(const char* label) : label_(label) { snapshot("before"); }
  ~HeapStage() { finish(); }
  void finish() {
    if (finished_) return;
    finished_ = true;
    snapshot("after");
  }

 private:
  void snapshot(const char* phase) const {
    multi_heap_info_t internal{}, psram{};
    heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    char line[256];
    const int n = snprintf(line, sizeof(line),
                           "[perf] %s %s internal=%zu largest=%zu min=%zu psram=%zu largest=%zu min=%zu\r\n",
                           label_, phase, internal.total_free_bytes, internal.largest_free_block,
                           internal.minimum_free_bytes, psram.total_free_bytes, psram.largest_free_block,
                           psram.minimum_free_bytes);
    writeLine(line, n, sizeof(line));
  }
  const char* label_;
  bool finished_ = false;
};

}  // namespace perf
}  // namespace platform

#define ADBLOCK_PERF_SAMPLE(var, label)         \
  static std::atomic<uint32_t> var##_counter{0}; \
  ::platform::perf::Sample var(label, var##_counter)
#define ADBLOCK_PERF_HEAP(var, label) ::platform::perf::HeapStage var(label)
#define ADBLOCK_PERF_END(var) var.finish()
#else
#define ADBLOCK_PERF_SAMPLE(var, label) ((void)0)
#define ADBLOCK_PERF_HEAP(var, label) ((void)0)
#define ADBLOCK_PERF_END(var) ((void)0)
#endif

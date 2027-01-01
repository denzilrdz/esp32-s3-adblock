#pragma once
// One growing block of memory from a place the owner chooses. On the device that is PSRAM
// (platform::kLargeMemory): malloc() puts everything up to 4 KB into internal RAM first, so
// thousands of small objects (Strings) use up what Wi-Fi and TLS need.
//
// Running out of this memory never aborts: append() returns false and changes nothing, and ok()
// stays false from then on, so a gap can't go unnoticed.
// The few small objects around a block (a RuleList from make_shared: ~60 bytes) are ordinary
// allocations from internal RAM and abort like any `new` in this firmware.

#include <cstddef>
#include <cstring>
#include <type_traits>
#include <utility>

namespace util {

// alloc() returns null if there is no room. Without functions: no memory at all.
struct Memory {
  void* (*alloc)(size_t bytes) = nullptr;
  void (*release)(void* p) = nullptr;
};

template <typename T>
class Block {
  static_assert(std::is_trivially_copyable_v<T>, "moved with memcpy");

 public:
  Block() = default;
  explicit Block(Memory memory) : memory_(memory) {}
  ~Block() { free(); }
  Block(const Block&) = delete;
  Block& operator=(const Block&) = delete;
  Block(Block&& other) noexcept { swap(other); }
  Block& operator=(Block&& other) noexcept {
    Block moved(std::move(other));
    swap(moved);
    return *this;
  }

  const T* data() const { return data_; }  // null while empty
  T* data() { return data_; }
  size_t size() const { return size_; }
  const T& operator[](size_t i) const { return data_[i]; }
  bool ok() const { return ok_; }
  Memory memory() const { return memory_; }

  // Room for `capacity` elements in all, not one more.
  bool reserve(size_t capacity) { return capacity <= capacity_ || resize(capacity); }

  bool append(const T* p, size_t n) {
    if (!ok_) return false;
    if (n == 0) return true;
    if (n > capacity_ - size_) {
      // Twice the room if possible; in tight memory less, but not one copy per call.
      size_t extra = capacity_;
      while (!resize(size_ + n + extra)) {
        if (!extra) return ok_ = false;
        extra /= 4;
      }
    }
    memcpy(data_ + size_, p, n * sizeof(T));
    size_ += n;
    return true;
  }
  bool push(T v) { return append(&v, 1); }

  void truncate(size_t size) {
    if (size < size_) size_ = size;
  }
  // Gives unused room back, if there is memory for the smaller copy.
  void trim() {
    if (size_ == 0) {
      free();
    } else if (size_ < capacity_) {
      resize(size_);
    }
  }

 private:
  bool resize(size_t capacity) {  // at least size_, not 0
    T* p = memory_.alloc ? static_cast<T*>(memory_.alloc(capacity * sizeof(T))) : nullptr;
    if (!p) return false;
    if (size_) memcpy(p, data_, size_ * sizeof(T));
    free();
    data_ = p;
    capacity_ = capacity;
    return true;
  }
  void free() {
    if (data_) memory_.release(data_);
    data_ = nullptr;
    capacity_ = 0;
  }
  void swap(Block& o) noexcept {
    std::swap(memory_, o.memory_);
    std::swap(data_, o.data_);
    std::swap(size_, o.size_);
    std::swap(capacity_, o.capacity_);
    std::swap(ok_, o.ok_);
  }

  Memory memory_;
  T* data_ = nullptr;
  size_t size_ = 0, capacity_ = 0;
  bool ok_ = true;
};

using TextBlock = Block<char>;

}  // namespace util

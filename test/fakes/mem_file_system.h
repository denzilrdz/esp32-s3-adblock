#pragma once
// In-memory IFileSystem with a capacity limit and fault injection.

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "hal/file_system.h"

class MemFileSystem final : public hal::IFileSystem {
 public:
  using Bytes = std::vector<uint8_t>;
  using Files = std::map<std::string, Bytes>;

  explicit MemFileSystem(size_t capacity = 8 * 1024 * 1024) : capacity_(capacity) {}

  std::unique_ptr<hal::IFile> open(const char* path, hal::FileMode mode) override {
    if (unmounted) return nullptr;
    if (mode == hal::FileMode::kRead) {
      if (failReadPath == path) return nullptr;
      auto it = files_.find(path);
      if (it == files_.end()) return nullptr;
      const size_t readable = shortReadPath == path ? shortReadAt : SIZE_MAX;
      return std::make_unique<File>(*this, it->second, false, readable, false);
    }
    if (failOpenWrite) return nullptr;
    Bytes& b = files_[path];
    b.clear();
    changed();
    return std::make_unique<File>(*this, b, true, SIZE_MAX, corruptWritePath == path);
  }
  bool exists(const char* path) const override { return unmounted || files_.count(path) > 0; }
  bool remove(const char* path) override {
    if (unmounted || failRemovePath == path || openPath == path || files_.erase(path) == 0) return false;
    changed();
    return true;
  }
  bool rename(const char* from, const char* to) override {
    if (unmounted || failRename || failRenameFrom.count(from) || openPath == from) return false;
    auto it = files_.find(from);
    if (it == files_.end() || files_.count(to)) return false;
    files_[to] = std::move(it->second);
    files_.erase(from);
    changed();
    return true;
  }
  size_t freeBytes() const override {
    if (unmounted) return 0;
    size_t used = 0;
    for (const auto& f : files_) used += f.second.size();
    return used >= capacity_ ? 0 : capacity_ - used;
  }

  // Test helpers.
  void put(const std::string& path, const Bytes& data) { files_[path] = data; }
  const Bytes* get(const std::string& path) const {
    auto it = files_.find(path);
    return it == files_.end() ? nullptr : &it->second;
  }

  const Files& files() const { return files_; }  // what a power cut now would leave
  void restore(const Files& files) { files_ = files; }

  std::string failReadPath;    // open for reading fails (the file still exists())
  std::string failRemovePath;  // remove fails
  std::string openPath;        // held open by an index: LittleFS won't remove or rename it
  std::string shortReadPath;   // opens, but reads stop at byte shortReadAt (a flash read error)
  size_t shortReadAt = 0;
  std::string corruptWritePath;          // writes succeed, but one stored bit is wrong
  std::set<std::string> failRenameFrom;  // renaming one of these fails
  std::function<void()> onChange;        // after each create, remove and rename: a crash point
  std::function<void()> onWrite;         // before each write: e.g. let flash time pass on a clock
  std::function<void()> onWriteStep;     // halfway through and after each write: a crash point
  bool failOpenWrite = false;
  bool failRename = false;
  bool unmounted = false;  // nothing works, and nothing is known to be missing

 private:
  class File final : public hal::IFile {
   public:
    File(MemFileSystem& fs, Bytes& data, bool writable, size_t readable, bool corrupt)
        : fs_(fs), data_(data), writable_(writable), readable_(readable), corrupt_(corrupt) {}
    size_t read(uint8_t* buf, size_t len) override {
      const size_t end = std::min(readable_, data_.size());
      size_t n = std::min(len, end - std::min(pos_, end));
      if (n) memcpy(buf, data_.data() + pos_, n);
      pos_ += n;
      return n;
    }
    size_t write(const uint8_t* buf, size_t len) override {
      if (!writable_) return 0;
      if (fs_.onWrite) fs_.onWrite();
      size_t n = std::min(len, fs_.freeBytes());
      const size_t half = n / 2;
      data_.insert(data_.end(), buf, buf + half);
      if (fs_.onWriteStep) fs_.onWriteStep();
      data_.insert(data_.end(), buf + half, buf + n);
      if (corrupt_ && n) data_.back() ^= 1;
      if (fs_.onWriteStep) fs_.onWriteStep();
      pos_ = data_.size();
      return n;
    }
    bool seek(size_t pos) override {
      if (pos > data_.size()) return false;
      pos_ = pos;
      return true;
    }
    size_t size() const override { return data_.size(); }
    bool flush() override { return true; }

   private:
    MemFileSystem& fs_;
    Bytes& data_;
    bool writable_;
    size_t readable_;
    bool corrupt_;
    size_t pos_ = 0;
  };

  void changed() {
    if (onChange) onChange();
  }

  size_t capacity_;
  Files files_;
};

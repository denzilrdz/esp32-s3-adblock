#pragma once
// What the simulated board keeps in a folder instead of flash, so that it survives a restart and a
// kill in the middle of a write: files (LittleFS) and settings (NVS).

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "hal/file_system.h"
#include "hal/kv_store.h"

namespace sim {

class DiskFiles final : public hal::IFileSystem {
 public:
  explicit DiskFiles(const std::string& root) : root_(root) { mkdir(root.c_str(), 0700); }
  std::unique_ptr<hal::IFile> open(const char* path, hal::FileMode mode) override {
    FILE* f = fopen(at(path).c_str(), mode == hal::FileMode::kRead ? "rb" : "wb");
    return f ? std::make_unique<File>(f) : nullptr;
  }
  bool exists(const char* path) const override {
    struct stat st;
    return stat(at(path).c_str(), &st) == 0;
  }
  bool remove(const char* path) override { return unlink(at(path).c_str()) == 0; }
  bool rename(const char* from, const char* to) override {
    return !exists(to) && ::rename(at(from).c_str(), at(to).c_str()) == 0;
  }
  size_t freeBytes() const override { return 4 * 1024 * 1024; }

 private:
  class File final : public hal::IFile {
   public:
    explicit File(FILE* f) : f_(f) {}
    ~File() override { fclose(f_); }
    size_t read(uint8_t* buf, size_t len) override { return fread(buf, 1, len, f_); }
    size_t write(const uint8_t* buf, size_t len) override { return fwrite(buf, 1, len, f_); }
    bool seek(size_t pos) override { return fseek(f_, static_cast<long>(pos), SEEK_SET) == 0; }
    size_t size() const override {
      struct stat st;
      fflush(f_);
      return fstat(fileno(f_), &st) == 0 ? static_cast<size_t>(st.st_size) : 0;
    }
    bool flush() override { return fflush(f_) == 0; }

   private:
    FILE* f_;
  };
  std::string at(const char* path) const { return root_ + path; }
  std::string root_;
};

// One file per key, replaced in one step like an entry in NVS.
class DiskSettings final : public hal::IKeyValueStore {
 public:
  explicit DiskSettings(const std::string& root) : root_(root) { mkdir(root.c_str(), 0700); }

  bool getString(const char* key, char* out, size_t cap) const override {
    std::string v;
    if (!get(key, v) || v.size() >= cap) return false;
    memcpy(out, v.c_str(), v.size() + 1);
    return true;
  }
  bool setString(const char* key, const char* v) override { return put(key, v, strlen(v)); }
  bool getU32(const char* key, uint32_t& out) const override { return getPlain(key, out); }
  bool setU32(const char* key, uint32_t v) override { return put(key, &v, sizeof(v)); }
  bool getBool(const char* key, bool& out) const override { return getPlain(key, out); }
  bool setBool(const char* key, bool v) override { return put(key, &v, sizeof(v)); }
  bool getI64(const char* key, int64_t& out) const override { return getPlain(key, out); }
  bool setI64(const char* key, int64_t v) override { return put(key, &v, sizeof(v)); }
  bool getBlob(const char* key, uint8_t* out, size_t cap, size_t& len) const override {
    std::string v;
    if (!get(key, v) || v.size() > cap) return false;
    memcpy(out, v.data(), v.size());
    len = v.size();
    return true;
  }
  bool setBlob(const char* key, const uint8_t* data, size_t len) override { return put(key, data, len); }
  bool erase(const char* key) override { return unlink(at(key).c_str()) == 0; }

 private:
  template <typename T>
  bool getPlain(const char* key, T& out) const {
    std::string v;
    if (!get(key, v) || v.size() != sizeof(T)) return false;
    memcpy(&out, v.data(), sizeof(T));
    return true;
  }
  bool get(const char* key, std::string& out) const {
    FILE* f = fopen(at(key).c_str(), "rb");
    if (!f) return false;
    char buf[1024];
    for (size_t n; (n = fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    fclose(f);
    return true;
  }
  bool put(const char* key, const void* data, size_t len) {
    const std::string to = at(key), next = to + ".new";
    FILE* f = fopen(next.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(data, 1, len, f) == len;
    return (fclose(f) == 0) && ok && ::rename(next.c_str(), to.c_str()) == 0;
  }
  std::string at(const char* key) const { return root_ + "/" + key; }
  std::string root_;
};

}  // namespace sim

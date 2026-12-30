#pragma once
// The flash partition of the file system (LittleFS on the device), before it is mounted.

namespace hal {

class IStoragePartition {
 public:
  virtual ~IStoragePartition() = default;
  virtual bool mount() = 0;  // never formats
  // Certainly never written: only erased flash (0xFF) where a file system starts. False if
  // that can't be read.
  virtual bool blank() = 0;
  virtual bool format() = 0;  // everything on it is lost
};

}  // namespace hal

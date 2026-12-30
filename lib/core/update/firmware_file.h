#pragma once
// Is this file an update for this board? Arduino's Update only looks at the first byte (0xE9), and a
// factory image has the same one: it starts with the bootloader.

#include <cstddef>
#include <cstdint>

namespace update {

enum class FileKind : uint8_t {
  kUnknown,   // too little of it seen (at the end of the file: not an update)
  kFirmware,  // an app for the ESP32-S3
  kFactory,   // an image, but no app: factory-….bin, for a new board
  kOther,     // no image, or one for another chip
};

// Feed it the start of the file, in pieces of any size, before writing each piece.
class FirmwareHead {
 public:
  FileKind feed(const uint8_t* data, size_t len);
  FileKind kind() const { return kind_; }

 private:
  uint8_t head_[36] = {};
  uint8_t have_ = 0;
  FileKind kind_ = FileKind::kUnknown;
};

// What to tell the owner about a file that is not an update.
const char* notFirmwareText(FileKind kind);

}  // namespace update

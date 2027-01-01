#pragma once
// Is this file an update for this board? Arduino's Update only looks at the first byte (0xE9), and a
// factory image has the same one: it starts with the bootloader.

#include <cstddef>
#include <cstdint>

#include "update/signature.h"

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

// One request to /api/firmware: may its file be made the one that starts next? The web server hands
// over every file in a request, and the request can still fail after a file is complete.
class FirmwareUpload {
 public:
  bool startFile();  // false: a second file. The whole request is refused then.
  void endFile();
  void refuse(int status, const char* text);  // static text; the first reason stays
  const char* fault() const { return fault_; }
  int status() const { return status_; }
  bool ready() const { return complete_ && !fault_; }  // exactly one file, complete, an update

  FirmwareHead head;
  SignedFile file;
  Allow allow = Allow::kSigned;

 private:
  const char* fault_ = nullptr;
  int status_ = 200;
  bool started_ = false, complete_ = false;
};

}  // namespace update

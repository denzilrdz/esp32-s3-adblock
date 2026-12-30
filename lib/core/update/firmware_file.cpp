#include "update/firmware_file.h"

namespace update {

namespace {
constexpr uint8_t kImageMagic = 0xE9;
constexpr uint8_t kChipEsp32S3 = 9;
constexpr uint32_t kAppDescriptorMagic = 0xABCD5432;
}  // namespace

FileKind FirmwareHead::feed(const uint8_t* data, size_t len) {
  if (kind_ != FileKind::kUnknown) return kind_;
  for (size_t i = 0; i < len && have_ < sizeof(head_); i++) head_[have_++] = data[i];
  if (have_ < sizeof(head_)) return kind_;
  // esp_image_header_t (24 bytes): magic at 0, chip id at 12. Then the first segment's header (8);
  // in an app the segment starts with the app descriptor.
  const uint32_t descriptor = static_cast<uint32_t>(head_[32]) | static_cast<uint32_t>(head_[33]) << 8 |
                              static_cast<uint32_t>(head_[34]) << 16 | static_cast<uint32_t>(head_[35]) << 24;
  if (head_[0] != kImageMagic || head_[12] != kChipEsp32S3 || head_[13] != 0)
    kind_ = FileKind::kOther;
  else
    kind_ = descriptor == kAppDescriptorMagic ? FileKind::kFirmware : FileKind::kFactory;
  return kind_;
}

const char* notFirmwareText(FileKind kind) {
  return kind == FileKind::kFactory
             ? "This is the file for a new board. Choose firmware-esp32s3-….bin. Nothing changed."
             : "This file isn't an update for this board. Choose firmware-esp32s3-….bin. Nothing changed.";
}

bool FirmwareUpload::startFile() {
  if (started_) refuse(400, "Send one file at a time. Nothing changed.");
  const bool first = !started_;
  started_ = true;
  return first;
}

void FirmwareUpload::endFile() {
  if (head.kind() != FileKind::kFirmware) refuse(400, notFirmwareText(head.kind()));
  complete_ = true;
}

void FirmwareUpload::refuse(int status, const char* text) {
  if (fault_) return;
  fault_ = text;
  status_ = status;
}

}  // namespace update

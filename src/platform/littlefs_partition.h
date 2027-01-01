#pragma once
// hal::IStoragePartition over Arduino's LittleFS (the partition labelled "spiffs").

#include <LittleFS.h>
#include <esp_partition.h>

#include "hal/storage.h"

namespace platform {

class LittleFsPartition final : public hal::IStoragePartition {
 public:
  // Never begin(true): that formats after any failed mount.
  bool mount() override { return LittleFS.begin(false); }
  bool format() override { return LittleFS.format(); }

  // LittleFS keeps its superblock in the first two 4 KB blocks, and always at least one copy.
  // 64 KB, so that a foreign image that starts a little later counts as used too.
  bool blank() override {
    const esp_partition_t* p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_SPIFFS, "spiffs");
    if (!p) return false;
    uint8_t buf[256];
    for (size_t at = 0; at < 64 * 1024; at += sizeof(buf)) {
      if (esp_partition_read(p, at, buf, sizeof(buf)) != ESP_OK) return false;
      for (const uint8_t b : buf)
        if (b != 0xFF) return false;
    }
    return true;
  }
};

}  // namespace platform

#pragma once
// Whether the running image is a new one that the bootloader would replace by the previous
// version at the next restart (ARCHITECTURE.md §9). Reads flash: not for a hot path.

#include <esp_ota_ops.h>

namespace platform {

inline bool pendingVerify() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

}  // namespace platform

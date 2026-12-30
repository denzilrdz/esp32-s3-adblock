#include "platform/hung_start.h"

#include <esp_attr.h>
#include <esp_private/system_internal.h>
#include <esp_rom_sys.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "diag/hung_start.h"
#include "platform/restart_info.h"

namespace platform {

namespace {

constexpr uint32_t kMark = 0x57494649;  // "WIFI"; anything else: no mark

RTC_NOINIT_ATTR uint32_t gStartMark;  // garbage after a power cut
esp_timer_handle_t gTimer = nullptr;

// esp_timer task. No heap, no logger: either may be what setup() is stuck on.
void onHungStart(void*) {
  if (gStartMark != kMark) return;
  esp_rom_printf("[E][boot] Wi-Fi did not start: restarting without the custom rules\n");
  noteRestart("start hung: custom rules not loaded");
  // Not esp_restart(): it first runs shutdown handlers, esp_wifi_stop() among them, which
  // could wait for the very call that hangs.
  vTaskSuspendAll();
  esp_restart_noos();
}

}  // namespace

bool guardStart(bool updatePending) {
  const diag::ResetCause cause = diag::resetCauseFromIdf(static_cast<int>(esp_reset_reason()));
  const bool lean = diag::leanStart(cause, gStartMark == kMark);
  gStartMark = updatePending ? 0 : kMark;  // after a rollback the old version starts normally
  if (diag::restartHungStart(lean, updatePending)) {
    esp_timer_create_args_t args = {};
    args.callback = onHungStart;
    args.name = "hung_start";
    if (esp_timer_create(&args, &gTimer) == ESP_OK)
      esp_timer_start_once(gTimer, static_cast<uint64_t>(diag::kHungStartMs) * 1000);
  }
  return lean;
}

void radioStarted() {
  gStartMark = 0;
  if (gTimer) esp_timer_stop(gTimer);  // an error if it isn't running: fine
}

}  // namespace platform

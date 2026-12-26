#pragma once
// Does a device on the LAN answer for this IPv4 address?

#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <lwip/etharp.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>

#include <atomic>

namespace platform {

// `ip` in network byte order. Blocks the caller for up to ~1 s (web task only: never the
// DNS tasks). Nothing answers from outside the current subnet, and a device
// that has just been switched off still counts for up to 5 minutes (lwIP's ARP cache).
inline bool addressAnswers(uint32_t ip) {
  // Static: a callback lwIP runs late must never write to a finished stack frame.
  static std::atomic<bool> found;
  static std::atomic<uint32_t> target;
  found = false;
  target = ip;
  auto ask = [](void*) {
    esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    struct netif* nif = sta ? static_cast<struct netif*>(esp_netif_get_netif_impl(sta)) : nullptr;
    if (!nif) return;
    ip4_addr_t addr;
    addr.addr = target;
    struct eth_addr* mac = nullptr;
    const ip4_addr_t* entry = nullptr;
    if (etharp_find_addr(nif, &addr, &mac, &entry) >= 0)
      found = true;
    else
      etharp_request(nif, &addr);
  };
  for (int i = 0; i < 5 && !found; i++) {
    tcpip_callback(ask, nullptr);
    vTaskDelay(pdMS_TO_TICKS(200));
  }
  return found;
}

}  // namespace platform

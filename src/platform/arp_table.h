#pragma once
// hal::IArpTable: reads lwIP's ARP table for the DNS tasks. Raw lwIP calls belong in its own
// thread, so this posts a message there and waits a few microseconds for it. It never
// blocks: the messages are allocated once, posting never waits, and the wait is a short spin
// (the thread runs on the other core, above every task of ours). Whatever goes wrong is "not
// known", and asked for again.

#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <lwip/etharp.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>

#include <atomic>
#include <cstring>

#include "hal/arp_table.h"

namespace platform {

class ArpTable final : public hal::IArpTable {
 public:
  static constexpr int64_t kMaxWaitUs = 200;

  // Boot, before the DNS tasks start. False: no memory for a message, MACs may stay unknown.
  bool begin() {
    bool ok = true;
    for (Slot& s : slots_) {
      if (!s.message) s.message = tcpip_callbackmsg_new(&lookUp, &s);
      ok = ok && s.message;
    }
    return ok;
  }

  bool macOf(uint32_t ip, uint8_t (&mac)[6]) override {
    if (*reinterpret_cast<const uint8_t*>(&ip) == 127) return false;
    for (Slot& s : slots_) {
      State expected = State::kFree;
      if (!s.message || !s.state.compare_exchange_strong(expected, State::kAsked)) continue;
      s.ip = ip;
      return ask(s, mac);
    }
    return false;
  }

 private:
  // kAsked: until lwIP's thread has written the answer. kAbandoned: nobody waits any more, that
  // thread frees the slot.
  enum class State : uint8_t { kFree, kAsked, kDone, kAbandoned };
  struct Slot {
    tcpip_callback_msg* message = nullptr;
    std::atomic<State> state{State::kFree};
    uint32_t ip = 0;
    uint8_t mac[6] = {0};
    bool found = false;
  };

  static bool ask(Slot& s, uint8_t (&mac)[6]) {
    if (tcpip_callbackmsg_trycallback(s.message) != ERR_OK) {
      s.state = State::kFree;
      return false;
    }
    const int64_t start = esp_timer_get_time();
    while (s.state != State::kDone) {
      if (esp_timer_get_time() - start >= kMaxWaitUs) {
        State expected = State::kAsked;
        if (s.state.compare_exchange_strong(expected, State::kAbandoned)) return false;
        break;  // done just now
      }
      esp_rom_delay_us(2);
    }
    const bool found = s.found;
    if (found) memcpy(mac, s.mac, 6);
    s.state = State::kFree;
    return found;
  }

  static void lookUp(void* ctx) {
    Slot& s = *static_cast<Slot*>(ctx);
    ip4_addr_t ip;
    ip.addr = s.ip;
    s.found = false;
    for (struct netif* nif = netif_list; nif && !s.found; nif = nif->next) {
      struct eth_addr* eth = nullptr;
      const ip4_addr_t* entry = nullptr;
      if (etharp_find_addr(nif, &ip, &eth, &entry) < 0 || !eth) continue;
      memcpy(s.mac, eth->addr, 6);
      s.found = true;
    }
    State expected = State::kAsked;
    if (!s.state.compare_exchange_strong(expected, State::kDone)) s.state = State::kFree;
  }

  Slot slots_[2];  // one per DNS task (UDP, TCP)
};

}  // namespace platform

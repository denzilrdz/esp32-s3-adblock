#pragma once
// hal::ILanListener on two raw lwIP pcbs: no socket (there are only 16) and no task. They are made,
// used and removed in lwIP's own thread, where the packets arrive too: those are copied into the
// inbox and nothing else.
//
// Port 67 belongs to the DHCP server while the setup hotspot runs, and that one doesn't notice when it
// can't have it. So this listens as a station only. After the setup the board restarts, and a running
// one never opens the hotspot. DHCP is never answered here.
//
// Both pcbs are bound to any address, so they outlive a lost Wi-Fi and a new address of the board.

#include <lwip/udp.h>

#include <atomic>

#include "clients/device_finder.h"
#include "hal/lan_listener.h"

namespace platform {

class LanListener final : public hal::ILanListener {
 public:
  void begin(clients::LanInbox& inbox) { inbox_ = &inbox; }  // which stays for good
  void listen(bool on) override;
  void ask(const uint8_t* msg, size_t len) override;

 private:
  static void apply(void* self);  // these in lwIP's thread
  static void send(void* self);
  static void dhcp(void* self, udp_pcb* pcb, pbuf* p, const ip_addr_t* from, u16_t port);
  static void mdns(void* self, udp_pcb* pcb, pbuf* p, const ip_addr_t* from, u16_t port);

  clients::LanInbox* inbox_ = nullptr;
  std::atomic<bool> wanted_{false}, listening_{false};
  std::atomic<bool> applying_{false}, sending_{false};  // posted, not run yet
  uint32_t triedMs_ = 0;                                // the caller's
  uint8_t msg_[clients::kMdnsQuestionBytes];            // lwIP's while sending_
  size_t msgLen_ = 0;
  udp_pcb* dhcp_ = nullptr;  // from here on lwIP's thread only
  udp_pcb* mdns_ = nullptr;
  uint16_t askedId_ = 0;  // of the last question
};

}  // namespace platform

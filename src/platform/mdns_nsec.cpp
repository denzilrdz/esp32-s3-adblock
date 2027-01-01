#include "platform/mdns_nsec.h"

#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <lwip/netif.h>
#include <mdns.h>

#include <cstring>

#include "dns/mdns_nsec.h"

// The mDNS component answers a question for our IPv6 address (AAAA) with the IPv4 one and
// never says that there is no other, so macOS waits 5 s before getaddrinfo() returns.
//
// REMOVE THIS once the component sends the NSEC record itself: this file, lib/core/dns/mdns_nsec.*
// with its test and fuzz target, and tools/mdns_wrap.py. Upstream (espressif/esp-protocols):
// issue #1151, pull requests #1160, #1245 and #1248, all open in 2026-12.
//
// tools/mdns_wrap.py links the component's calls of mdns_priv_if_write() to the function
// below. That one is private, so the script knows the exact library (espressif/mdns 1.13.1)
// and stops the build at another one. Check these in the new version's source, then change
// the script:
//  - Does append_answer() in mdns_send.c write an NSEC now? Then remove all this.
//  - mdns_networking_lwip.c: mdns_priv_if_write() has the parameters below, only reads `data`,
//    and every packet leaves through it.
//  - Every call still comes with the component's service lock held (mdns_priv_service_lock()):
//    that is what protects the static `copy`.

extern "C" {
// The first parameter is mdns_if_t, an enum of the component's private header.
size_t __real_mdns_priv_if_write(int tcpip_if, mdns_ip_protocol_t ip_protocol, const esp_ip_addr_t* ip,
                                 uint16_t port, uint8_t* data, size_t len);
size_t __wrap_mdns_priv_if_write(int tcpip_if, mdns_ip_protocol_t ip_protocol, const esp_ip_addr_t* ip,
                                 uint16_t port, uint8_t* data, size_t len);
}

namespace {

const char* gHost = nullptr;

// Any IPv6 address, also one that is still being checked for duplicates.
bool hasIpv6(const char* key) {
  esp_netif_t* handle = esp_netif_get_handle_from_ifkey(key);
  const netif* n = handle ? static_cast<const netif*>(esp_netif_get_netif_impl(handle)) : nullptr;
  if (!n) return false;
  for (int i = 0; i < LWIP_IPV6_NUM_ADDRESSES; i++)
    if (netif_ip6_addr_state(n, i) != IP6_ADDR_INVALID) return true;
  return false;
}

}  // namespace

namespace platform {

void setMdnsNsecHost(const char* host) {
  gHost = host;
}

}  // namespace platform

// Whatever isn't as expected goes out as it came. So does a reply to another port than 5353: that
// is a plain DNS program, and some (dnspython) refuse a whole reply with a compressed name in NSEC.
size_t __wrap_mdns_priv_if_write(int tcpip_if, mdns_ip_protocol_t ip_protocol, const esp_ip_addr_t* ip,
                                 uint16_t port, uint8_t* data, size_t len) {
  static uint8_t copy[512];  // our replies have about 200 bytes
  if (gHost && data && ip_protocol == MDNS_IP_PROTOCOL_V4 && port == 5353 && len <= sizeof(copy)) {
    memcpy(copy, data, len);
    const size_t longer = dns::appendMdnsNsec(copy, len, sizeof(copy), gHost);
    if (longer > len && !hasIpv6("WIFI_STA_DEF") && !hasIpv6("WIFI_AP_DEF"))
      return __real_mdns_priv_if_write(tcpip_if, ip_protocol, ip, port, copy, longer) == longer ? len : 0;
  }
  return __real_mdns_priv_if_write(tcpip_if, ip_protocol, ip, port, data, len);
}

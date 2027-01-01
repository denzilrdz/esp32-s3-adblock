#include "platform/lan_listener.h"

#include <Arduino.h>
#include <esp_netif.h>
#include <esp_netif_net_stack.h>
#include <esp_wifi.h>
#include <lwip/ip.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>

#include <cstring>
#include <initializer_list>

namespace platform {

namespace {

constexpr u16_t kDhcpServer = 67, kMdns = 5353;
constexpr uint32_t kRetryMs = 5000;

// senderMac() relies on these.
#if IP_REASSEMBLY || ETH_PAD_SIZE || ETHARP_SUPPORT_VLAN
#error "lwIP is built differently: check where the Ethernet header is (senderMac)"
#endif

// The MAC that sent the packet being handled. ethernet_input() hands it on in the same buffer, so its
// Ethernet header is still in front of the IP header. The ARP table can't tell: it has 10 entries. False:
// from the board itself, which has no such header.
bool senderMac(const ip_addr_t* from, uint8_t (&mac)[6]) {
  const netif* const nif = ip_current_input_netif();
  const uint8_t* const ip = reinterpret_cast<const uint8_t*>(ip4_current_header());
  if (!nif || !ip || !(nif->flags & NETIF_FLAG_ETHERNET)) return false;
  if (ip4_addr_cmp(ip_2_ip4(from), netif_ip4_addr(nif)) || ip4_addr_isloopback(ip_2_ip4(from))) return false;
  if (ip[-2] != 0x08 || ip[-1] != 0x00) return false;  // IPv4
  memcpy(mac, ip - 8, sizeof(mac));
  return true;
}

}  // namespace

void LanListener::listen(bool on) {
  wanted_ = on;
  if (on == listening_ || !inbox_ || applying_) return;
  if (on) {
    wifi_mode_t mode;
    if (triedMs_ && millis() - triedMs_ < kRetryMs) return;
    triedMs_ = millis() | 1;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode != WIFI_MODE_STA) return;
  }
  applying_ = true;
  if (tcpip_try_callback(apply, this) != ERR_OK) applying_ = false;
}

void LanListener::apply(void* arg) {
  LanListener& l = *static_cast<LanListener*>(arg);
  bool on = l.wanted_;
  if (on && !l.dhcp_) {
    l.dhcp_ = udp_new_ip_type(IPADDR_TYPE_V4);
    l.mdns_ = udp_new_ip_type(IPADDR_TYPE_V4);
    on = l.dhcp_ && l.mdns_ && udp_bind(l.dhcp_, IP4_ADDR_ANY, kDhcpServer) == ERR_OK &&
         udp_bind(l.mdns_, IP4_ADDR_ANY, 0) == ERR_OK;
    if (on) {
      udp_set_multicast_ttl(l.mdns_, 255);
      udp_recv(l.dhcp_, dhcp, &l);
      udp_recv(l.mdns_, mdns, &l);
    }
  }
  if (!on) {  // switched off, or it failed half way
    for (udp_pcb** pcb : {&l.dhcp_, &l.mdns_}) {
      if (*pcb) udp_remove(*pcb);
      *pcb = nullptr;
    }
  }
  l.listening_ = on;
  l.applying_ = false;
}

void LanListener::ask(const uint8_t* msg, size_t len) {
  if (!listening_ || sending_ || len > sizeof(msg_)) return;
  memcpy(msg_, msg, len);
  msgLen_ = len;
  sending_ = true;
  if (tcpip_try_callback(send, this) != ERR_OK) sending_ = false;
}

void LanListener::send(void* arg) {
  LanListener& l = *static_cast<LanListener*>(arg);
  esp_netif_t* const sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  netif* const nif = sta ? static_cast<netif*>(esp_netif_get_netif_impl(sta)) : nullptr;
  pbuf* const p = l.mdns_ && nif && netif_is_up(nif)
                      ? pbuf_alloc(PBUF_TRANSPORT, static_cast<u16_t>(l.msgLen_), PBUF_RAM)
                      : nullptr;
  if (p) {
    l.askedId_ = static_cast<uint16_t>(l.msg_[0] << 8 | l.msg_[1]);
    ip_addr_t everybody;
    IP_ADDR4(&everybody, 224, 0, 0, 251);
    if (pbuf_take(p, l.msg_, static_cast<u16_t>(l.msgLen_)) == ERR_OK)
      udp_sendto_if(l.mdns_, p, &everybody, kMdns, nif);
    pbuf_free(p);
  }
  l.sending_ = false;
}

// What can't be a request is dropped before it takes a place from a real one.
void LanListener::dhcp(void* arg, udp_pcb*, pbuf* p, const ip_addr_t*, u16_t) {
  if (!p) return;
  clients::LanInbox& in = *static_cast<LanListener*>(arg)->inbox_;
  uint8_t* const room = in.open ? in.dhcp.claim(p->tot_len, millis()) : nullptr;
  if (room && pbuf_copy_partial(p, room, p->tot_len, 0) == p->tot_len &&
      clients::mayBeDhcpRequest(room, p->tot_len))
    in.dhcp.publish(p->tot_len);
  pbuf_free(p);
}

void LanListener::mdns(void* arg, udp_pcb*, pbuf* p, const ip_addr_t* from, u16_t port) {
  if (!p) return;
  const LanListener& l = *static_cast<LanListener*>(arg);
  clients::LanInbox& in = *l.inbox_;
  uint8_t mac[6];
  uint8_t* const room = in.open && from && port == kMdns && senderMac(from, mac)
                            ? in.mdns.claim(p->tot_len, millis())
                            : nullptr;
  if (room && pbuf_copy_partial(p, room, p->tot_len, 0) == p->tot_len &&
      clients::mayBeMdnsReply(room, p->tot_len, l.askedId_))
    in.mdns.publish(p->tot_len, ip_2_ip4(from)->addr, mac);
  pbuf_free(p);
}

}  // namespace platform

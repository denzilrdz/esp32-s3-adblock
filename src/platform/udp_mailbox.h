#pragma once
// A larger receive queue ("mailbox") for one UDP socket: the DNS port.
//
// The prebuilt lwIP gives every UDP socket room for 6 datagrams
// (CONFIG_LWIP_UDP_RECVMBOX_SIZE) and drops the next one without counting it. A browser
// asks for several names at once, with up to three lookups each. dns_io can't always take
// the first one in time: to return from select() it needs lwIP's core lock, which the
// tcpip task takes again for each packet that is already waiting. Measured on the board
// (2026-12): of 150 bursts of 7 lookups 19 lost one, and none of those reached dns_io. Each
// costs its user 1 to 5 s, until the device asks again.
//
// lwIP has no option for this per socket, so udp_mailbox.cpp uses its private structs.

namespace platform {

// A waiting datagram keeps its Wi-Fi receive buffer, and there are 32 of these for all
// traffic (CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM): a flood must leave some for the upstreams.
constexpr int kUdpMailboxSize = 16;

// Call right after socket(), before bind() and before any other task knows `fd`. False:
// nothing has changed, and the socket works with room for 6. close() frees the mailbox.
bool growUdpMailbox(int fd);

}  // namespace platform

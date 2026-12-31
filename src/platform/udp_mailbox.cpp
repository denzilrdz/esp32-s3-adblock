#include "platform/udp_mailbox.h"

#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <lwip/api.h>
#include <lwip/sockets.h>
#include <lwip/sys.h>
#include <lwip/udp.h>

extern "C" {  // it declares lwip_socket_dbg_get_socket() outside its own extern "C"
#include <lwip/priv/sockets_priv.h>
}

// Checked against ESP-IDF 5.5.5 (esp-lwip fd432e4e, "2.2.0"). This stops the build at an
// update on purpose. Check these in the new version's components/lwip, then change the number:
//  - api_msg.c, netconn_alloc(): recvmbox comes from sys_mbox_new(), and nothing else keeps a
//    copy of it or of its size.
//  - api_msg.c, netconn_drain(), called by netconn_free() at close(): empties conn->recvmbox
//    and frees it with sys_mbox_free(), so whichever mailbox is in place then.
//  - udp.c: a new pcb is only in udp_pcbs after udp_bind() or udp_connect(), so nothing can
//    arrive before.
//  - sys_arch.c: sys_mbox_new() returns ERR_MEM without leaving anything allocated.
// Or drop this file, if the libraries have a larger CONFIG_LWIP_UDP_RECVMBOX_SIZE by then.
static_assert(ESP_IDF_VERSION == ESP_IDF_VERSION_VAL(5, 5, 5),
              "new ESP-IDF: check the list above this line in udp_mailbox.cpp");
static_assert(CONFIG_LWIP_UDP_RECVMBOX_SIZE < platform::kUdpMailboxSize, "udp_mailbox.cpp isn't needed");
// Waiting datagrams keep their Wi-Fi receive buffers: at least half stay for the upstreams.
static_assert(platform::kUdpMailboxSize <= CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM / 2,
              "too large: a full queue would take most of the Wi-Fi receive buffers");

namespace platform {

bool growUdpMailbox(int fd) {
  const lwip_sock* sock = lwip_socket_dbg_get_socket(fd);
  netconn* conn = sock ? sock->conn : nullptr;
  // A new, unbound UDP socket whose mailbox is the usual one, and empty.
  if (!conn || conn->callback_arg.socket != fd || NETCONNTYPE_GROUP(netconn_type(conn)) != NETCONN_UDP ||
      !conn->pcb.udp || conn->pcb.udp->local_port != 0 || !sys_mbox_valid(&conn->recvmbox) ||
      uxQueueMessagesWaiting(conn->recvmbox->os_mbox) != 0 ||
      uxQueueSpacesAvailable(conn->recvmbox->os_mbox) != CONFIG_LWIP_UDP_RECVMBOX_SIZE)
    return false;
  sys_mbox_t bigger;
  if (sys_mbox_new(&bigger, kUdpMailboxSize) != ERR_OK) return false;
  sys_mbox_t old = conn->recvmbox;
  conn->recvmbox = bigger;
  sys_mbox_free(&old);
  return true;
}

}  // namespace platform

// libFuzzer target: an upstream DNS answer (from DoT/DoH/plain UDP, or the cache) on the
// way to a client: inspectResponse(), responseMatches(), stripTrailingOpt(), ageTtls(), setTtls()
// and finalizeForClient(), in the order the forwarder uses them.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "dns/message.h"

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static uint8_t msg[65535];
  static uint8_t out[65535];
  if (size < 2 || size - 2 > sizeof(msg)) return 0;

  // Two control bytes: query type/EDNS and reply options.
  const uint8_t ctl = data[0];
  const uint8_t opts = data[1];
  data += 2;
  size -= 2;

  static const uint16_t kTypes[] = {dns::kTypeA,   dns::kTypeAaaa, dns::kTypeHttps, dns::kTypeCname,
                                    dns::kTypeTxt, dns::kTypePtr,  dns::kTypeAny,   dns::kTypeSoa};
  dns::Query q;
  if (!dns::makeSelfQuery("example.com", kTypes[ctl & 7], q)) __builtin_trap();
  if (ctl & 0x08) {
    q.edns.present = true;
    q.edns.udpSize = (ctl & 0x10) ? dns::kMaxUdpPayload : dns::kMinUdpPayload;
    q.edns.dnssecOk = (ctl & 0x20) != 0;
  }
  if (ctl & 0x40) q.flags |= dns::flag::kCd;

  std::memcpy(msg, data, size);
  dns::ResponseInfo info;
  if (!dns::inspectResponse(msg, size, info)) return 0;
  (void)dns::responseMatches(msg, size, info.id, q);

  size_t len = size;
  if (info.hasOpt) {
    len = dns::stripTrailingOpt(msg, len, info);
    if (len == 0) return 0;
  }
  if (opts & 4)
    dns::setTtls(msg, len, 30);  // an old answer
  else
    dns::ageTtls(msg, len, opts & 0x3f);

  dns::ClientReplyOptions reply;
  reply.authenticatedUpstream = (opts & 0x40) != 0;
  reply.maxTtl = (opts & 1) ? 60 : UINT32_MAX;
  reply.stale = (opts & 2) != 0;
  reply.sizeLimit = (opts & 0x80) ? 65535 : q.udpReplyLimit();
  dns::finalizeForClient(msg, len, q, reply, out, sizeof(out));
  // In place, as the forwarder does when the answer buffer is reused.
  dns::finalizeForClient(msg, len, q, reply, msg, sizeof(msg));
  return 0;
}

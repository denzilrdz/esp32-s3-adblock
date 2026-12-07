// libFuzzer target: a client's DNS query (UDP/TCP payload from any LAN host) through
// parseQuery() and every reply built from it. A parsed query's synthesized replies must
// be well-formed responses (inspectResponse accepts them).

#include <cstddef>
#include <cstdint>

#include "dns/message.h"

namespace {

dns::Rcode rcodeFor(dns::ParseStatus st) {
  switch (st) {
    case dns::ParseStatus::kFormErr: return dns::Rcode::kFormErr;
    case dns::ParseStatus::kNotImp: return dns::Rcode::kNotImp;
    case dns::ParseStatus::kRefused: return dns::Rcode::kRefused;
    case dns::ParseStatus::kBadVers: return dns::Rcode::kBadVers;
    default: return dns::Rcode::kServFail;
  }
}

void expectResponse(const uint8_t* msg, size_t len) {
  dns::ResponseInfo info;
  if (len != 0 && !dns::inspectResponse(msg, len, info)) __builtin_trap();
}

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  static uint8_t out[4096];
  dns::Query q;
  const dns::ParseStatus st = dns::parseQuery(data, size, q);
  if (st == dns::ParseStatus::kDrop) return 0;
  if (st != dns::ParseStatus::kOk) {
    dns::buildErrorReply(q, rcodeFor(st), out, sizeof(out));
    return 0;
  }
  (void)q.udpReplyLimit();

  dns::BlockedReplyOptions blocked;
  expectResponse(out, dns::buildBlockedReply(q, blocked, out, sizeof(out)));
  blocked.ede = dns::kEdeFiltered;
  expectResponse(out, dns::buildBlockedReply(q, blocked, out, sizeof(out)));

  const uint8_t v4[4] = {192, 168, 1, 2};
  const uint8_t v6[16] = {0xfd, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
  expectResponse(out, dns::buildAddressReply(q, v4, v6, 60, out, sizeof(out)));
  expectResponse(out, dns::buildAddressReply(q, nullptr, nullptr, 60, out, sizeof(out)));
  expectResponse(out, dns::buildNegativeReply(q, dns::Rcode::kNxDomain, 60, out, sizeof(out)));
  expectResponse(out, dns::buildErrorReply(q, dns::Rcode::kServFail, out, sizeof(out)));

  dns::UpstreamQueryOptions up;
  dns::buildUpstreamQuery(q, 0x1234, up, out, sizeof(out));
  up.padding = false;
  dns::buildUpstreamQuery(q, 0x1234, up, out, sizeof(out));

  // Buffers too small for the reply: every builder must fail cleanly (return 0).
  const size_t small = size % 64;
  dns::buildBlockedReply(q, blocked, out, small);
  dns::buildAddressReply(q, v4, v6, 60, out, small);
  dns::buildUpstreamQuery(q, 0x1234, up, out, small);
  return 0;
}

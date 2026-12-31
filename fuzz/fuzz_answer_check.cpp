// libFuzzer target: the look at an answer before a client gets it (lib/core/dns/answer_check):
// CNAME targets, addresses and HTTPS hints in whatever an upstream sends. Byte 0: settings,
// query type and pauses; byte 1: what the rules say about each name in turn; then the answer.

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "dns/answer_check.h"

namespace {

struct Rules final : dns::IAnswerSources {
  explicit Rules(uint8_t c, uint8_t s) : ctl(c), steps(s) {}
  uint8_t answerProfile(uint32_t) override { return ctl & 0x10; }
  dns::ProfileStep answerProfileStep(uint8_t, const char* name, size_t len) override {
    look(name, len);
    return static_cast<dns::ProfileStep>((steps >> (asked % 3)) % 3);
  }
  dns::ListStep answerListStep(const char* name, size_t len) override {
    look(name, len);
    return static_cast<dns::ListStep>((steps >> (asked % 5)) & 3);
  }
  bool blockingOn() override { return ctl & 0x20; }
  bool listPaused(uint32_t, uint8_t) override { return ctl & 0x40; }
  void recordRefused(uint32_t) override { refused++; }
  void look(const char* name, size_t len) {
    asked++;
    if (len > dns::kMaxNameText || strlen(name) != len) abort();
    for (size_t i = 0; i < len; i++)
      if (name[i] <= 0x20 || name[i] > 0x7E || (name[i] >= 'A' && name[i] <= 'Z')) abort();
  }
  uint8_t ctl, steps;
  size_t asked = 0, refused = 0;
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size < 3) return 0;
  static const uint16_t kTypes[] = {dns::kTypeA, dns::kTypeAaaa, dns::kTypeHttps, dns::kTypeTxt};
  dns::Query q;
  if (!dns::makeSelfQuery("metrics.shop.example", kTypes[data[0] >> 2 & 3], q)) abort();
  dns::AnswerChecks checks;
  checks.cname = data[0] & 1;
  checks.rebind = data[0] & 2;
  Rules rules(data[0], data[1]);
  static dns::AnswerVerdict v;
  const bool refused = dns::refuseAnswer(rules, q, 0x1401A8C0, data + 2, size - 2, checks, v);
  if (rules.asked > 2 * (dns::kMaxAnswerChain + 1) || rules.refused != (refused ? 1u : 0u)) abort();
  if (refused != (v.why != dns::AnswerVerdict::Why::kFine) || strlen(v.target) != v.targetLen) abort();
  if (refused != (v.targetLen != 0) || (refused && !checks.any())) abort();
  if (!refused) return 0;
  uint8_t out[512];
  const size_t n = dns::buildRefusedReply(q, v, {}, out, sizeof(out));
  dns::ResponseInfo info;
  if (!dns::inspectResponse(out, n, info) || !dns::responseMatches(out, n, q.id, q)) abort();
  return 0;
}

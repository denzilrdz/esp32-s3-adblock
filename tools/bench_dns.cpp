// Standalone host microbenchmark. Build instructions in docs/PERFORMANCE.md.
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "blocklist/matcher.h"
#include "cache/response_cache.h"
#include "fakes/blocklist_builder.h"
#include "dns/message.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_clock.h"

namespace {
constexpr size_t kNames = 4096;
constexpr size_t kIterations = 1000000;
volatile size_t sink = 0;

struct Case {
  dns::Query query;
  testdns::Bytes packet;
  testdns::Bytes answer;
};

template <typename Fn>
void bench(const char* label, Fn fn) {
  size_t sum = 0;
  const auto start = std::chrono::steady_clock::now();
  for (size_t i = 0; i < kIterations; i++) sum += fn((i * 4051) % kNames);
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start);
  sink = sum;
  std::printf("%-20s %8.1f ns/op  checksum=%zu\n", label, double(ns.count()) / kIterations, sum);
}
}  // namespace

int main() {
  FakeClock clock;
  cache::CacheConfig cfg;
  const size_t bytes = cache::ResponseCache::requiredBytes(cfg);
  std::vector<uint64_t> memory((bytes + 7) / 8);
  cache::ResponseCache cache(cfg, memory.data(), clock);
  std::vector<Case> cases;
  cases.reserve(kNames);
  for (size_t i = 0; i < kNames; i++) {
    const std::string name = "www.host" + std::to_string(i) + ".example.com";
    auto pkt = testdns::makeQuery(name, dns::kTypeA);
    dns::Query q;
    if (dns::parseQuery(pkt.data(), pkt.size(), q) != dns::ParseStatus::kOk) return EXIT_FAILURE;
    auto answer = testdns::ResponseBuilder(1, name, dns::kTypeA).answerA(300, 1, 2, 3, 4).build();
    dns::ResponseInfo info;
    if (!dns::inspectResponse(answer.data(), answer.size(), info) ||
        !cache.insert(q, answer.data(), answer.size(), info)) return EXIT_FAILURE;
    cases.push_back({q, std::move(pkt), std::move(answer)});
  }
  // A 400k-name synthetic index approximates the installed table size, with
  // the same layout and a mix of full-name hits and parent-domain misses.
  const auto names = testbl::syntheticNames(400000);
  auto file = testbl::build(names);
  blocklist::IndexHolder index;
  index.publish(std::make_unique<blocklist::MemoryIndex>(file.data() + blocklist::kHeaderSize, names.size()));
  blocklist::Matcher matcher(index);
  std::printf("Cache bytes: %zu\n", bytes);
  uint8_t out[512];
  dns::ClientReplyOptions co;
  co.sizeLimit = sizeof(out);
  for (int repeat = 0; repeat < 5; repeat++) {
    bench("parse", [&](size_t i) {
      dns::Query q;
      return dns::parseQuery(cases[i].packet.data(), cases[i].packet.size(), q) == dns::ParseStatus::kOk;
    });
    bench("response match", [&](size_t i) {
      const auto& c = cases[i];
      return dns::responseMatches(c.answer.data(), c.answer.size(), 1, c.query);
    });
    bench("finalize", [&](size_t i) {
      const auto& c = cases[i];
      return dns::finalizeForClient(c.answer.data(), c.answer.size(), c.query, co, out, sizeof(out));
    });
    bench("blocklist", [&](size_t i) {
      const auto& q = cases[i].query;
      const auto& name = names[i * 97];
      return matcher.match(i % 2 ? name.data() : q.qname, i % 2 ? name.size() : q.qnameLen) ==
             blocklist::MatchResult::kBlocked;
    });
    bench("cache hit", [&](size_t i) { return cache.lookup(cases[i].query, out, sizeof(out)); });
  }
}

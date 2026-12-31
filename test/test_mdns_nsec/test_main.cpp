// Tests for lib/core/dns/mdns_nsec: the NSEC record added to our own mDNS replies.

#include <unity.h>

#include <cstring>
#include <string>

#include "dns/mdns_nsec.h"
#include "dns/name.h"
#include "fakes/dns_builder.h"
#include "fakes/fake_random.h"

using namespace testdns;

namespace {

constexpr uint16_t kReply = 0x8400;  // QR, AA: what the component sends
constexpr uint16_t kFlushIn = 0x8001;
constexpr uint16_t kAnswer = 6, kAuthority = 8, kAdditional = 10;  // where the header counts them
const Bytes kIp = {192, 168, 1, 53};
const Bytes kIp6(16, 0xFD);

struct Packet {
  Bytes b;
  explicit Packet(uint16_t flags = kReply) {
    put16(b, 0);
    put16(b, flags);
    for (int i = 0; i < 4; i++) put16(b, 0);
  }
  void count(size_t at) { b[at + 1]++; }
  Packet& question(const std::string& name, uint16_t type) {
    putName(b, name);
    put16(b, type);
    put16(b, 1);
    count(4);
    return *this;
  }
  Packet& data(uint16_t type, uint16_t cls, uint32_t ttl, const Bytes& d, size_t section) {
    put16(b, type);
    put16(b, cls);
    put32(b, ttl);
    put16(b, static_cast<uint16_t>(d.size()));
    b.insert(b.end(), d.begin(), d.end());
    count(section);
    return *this;
  }
  Packet& record(const std::string& name, uint16_t type, const Bytes& d, size_t section = kAnswer,
                 uint32_t ttl = 120, uint16_t cls = kFlushIn) {
    putName(b, name);
    return data(type, cls, ttl, d, section);
  }
  Packet& at(size_t pointer, uint16_t type, const Bytes& d, size_t section = kAnswer) {
    put16(b, static_cast<uint16_t>(0xC000 | pointer));
    return data(type, kFlushIn, 120, d, section);
  }
};

Bytes run(const Bytes& in, const char* host = "s3adblock", size_t room = 64) {
  Bytes b = in;
  b.resize(in.size() + room, 0xEE);
  const size_t n = dns::appendMdnsNsec(b.data(), in.size(), b.size(), host);
  TEST_ASSERT_TRUE(n == in.size() || n == in.size() + dns::kMdnsNsecBytes);
  for (size_t i = n; i < b.size(); i++) TEST_ASSERT_EQUAL_HEX8(0xEE, b[i]);
  b.resize(n);
  return b;
}

void assertUnchanged(const Bytes& in, const char* host = "s3adblock", size_t room = 64) {
  const Bytes got = run(in, host, room);
  TEST_ASSERT_EQUAL(in.size(), got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(in.data(), got.data(), in.size());
}

// `in` with one more additional record: the NSEC, its names pointing at `owner`.
void assertAdded(const Bytes& in, size_t owner, const char* host = "s3adblock", uint16_t cls = kFlushIn,
                 uint32_t ttl = 120, size_t room = 64) {
  Bytes want = in;
  want[11]++;
  put16(want, static_cast<uint16_t>(0xC000 | owner));
  put16(want, 47);
  put16(want, cls);
  put32(want, ttl);
  put16(want, 5);
  put16(want, static_cast<uint16_t>(0xC000 | owner));
  want.insert(want.end(), {0x00, 0x01, 0x40});  // only type 1 exists
  const Bytes got = run(in, host, room);
  TEST_ASSERT_EQUAL(want.size(), got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want.data(), got.data(), want.size());
}

Packet address() {
  return Packet().record("s3adblock.local", 1, kIp);
}

}  // namespace

void setUp() {}
void tearDown() {}

void test_the_exact_bytes() {
  // Written out once, without the helpers above.
  const Bytes in = {0,   0,    0x84, 0,   0,   0,   0,   1, 0,   0,   0,   0,   9,   's', '3',
                    'a', 'd',  'b',  'l', 'o', 'c', 'k', 5, 'l', 'o', 'c', 'a', 'l', 0,   0,
                    1,   0x80, 1,    0,   0,   0,   120, 0, 4,   192, 168, 1,   53};
  Bytes want = in;
  want[11] = 1;
  want.insert(want.end(), {0xC0, 12, 0, 47, 0x80, 1, 0, 0, 0, 120, 0, 5, 0xC0, 12, 0, 1, 0x40});
  const Bytes got = run(in);
  TEST_ASSERT_EQUAL(want.size(), got.size());
  TEST_ASSERT_EQUAL_HEX8_ARRAY(want.data(), got.data(), want.size());
}

void test_a_reply_that_repeats_the_question() {
  // To a sender that isn't on port 5353: the class has no cache-flush bit then.
  Packet p;
  p.question("s3adblock.local", 28).record("s3adblock.local", 1, kIp, kAnswer, 10, 1);
  assertAdded(p.b, 12 + 17 + 4, "s3adblock", 1, 10);
}

void test_compressed_names() {
  // SRV with the name written out in its data; the A record points there.
  Packet p;
  Bytes srv = {0, 0, 0, 0, 0, 80};
  putName(srv, "s3adblock.local");
  p.record("Blocker._http._tcp.local", 33, srv);
  const size_t name = p.b.size() - 17;
  p.at(name, 1, kIp, kAdditional);
  assertAdded(p.b, name);
  // A pointer to a pointer: ours goes straight to the name.
  Packet q = address();
  const size_t second = q.b.size();
  q.at(12, 16, {0});
  Packet r = q;
  r.at(second, 1, kIp);
  assertAdded(r.b, 12);
  // Only the end is compressed: "s3adblock" + pointer to "local".
  Packet s;
  s.record("local", 16, {0});
  const size_t owner = s.b.size();
  s.b.push_back(9);
  for (char c : std::string("s3adblock")) s.b.push_back(static_cast<uint8_t>(c));
  s.at(12, 1, kIp);
  assertAdded(s.b, owner);
}

void test_the_address_next_to_service_records() {
  Packet p;
  p.record("_http._tcp.local", 12, {0}).record("x._http._tcp.local", 16, {0});
  const size_t owner = p.b.size();
  p.record("s3adblock.local", 1, kIp, kAdditional);
  assertAdded(p.b, owner);
}

void test_the_case_of_the_name_does_not_matter() {
  assertAdded(Packet().record("S3AdBlock.LOCAL", 1, kIp).b, 12);
  assertAdded(address().b, 12, "S3ADBLOCK");
}

void test_room() {
  assertAdded(address().b, 12, "s3adblock", kFlushIn, 120, dns::kMdnsNsecBytes);
  for (size_t room = 0; room < dns::kMdnsNsecBytes; room++) assertUnchanged(address().b, "s3adblock", room);
  Bytes b = address().b;  // a capacity below the length can't be true
  TEST_ASSERT_EQUAL(b.size(), dns::appendMdnsNsec(b.data(), b.size(), b.size() - 1, "s3adblock"));
}

void test_a_name_out_of_reach_of_a_pointer() {
  for (int extra : {0, 1}) {
    Packet p;
    const size_t head = 12 + 1 + 10;  // root name
    p.record("", 16, Bytes(0x3FFF - head + static_cast<size_t>(extra)));
    p.record("s3adblock.local", 1, kIp);
    if (extra)
      assertUnchanged(p.b);
    else
      assertAdded(p.b, 0x3FFF);
  }
}

void test_only_plain_replies() {
  for (uint16_t flags : {0x0000, 0x0400, 0x8600, 0x8403, 0xA400}) {  // probe, .., TC, rcode, opcode
    Packet p(flags);
    p.record("s3adblock.local", 1, kIp, flags & 0x8000 ? kAnswer : kAuthority);
    assertUnchanged(p.b);
  }
}

void test_a_goodbye() {
  assertUnchanged(Packet().record("s3adblock.local", 1, kIp, kAnswer, 0).b);
  assertUnchanged(address().record("s3adblock.local", 1, kIp, kAnswer, 0).b);
}

void test_an_ipv6_address_anywhere() {
  for (size_t section : {kAnswer, kAuthority, kAdditional}) {
    assertUnchanged(address().record("s3adblock.local", 28, kIp6, section).b);
    assertUnchanged(
        Packet().record("s3adblock.local", 28, kIp6, section).record("s3adblock.local", 1, kIp).b);
    assertUnchanged(address().at(12, 28, kIp6, section).b);
  }
  assertUnchanged(address().record("s3adblock.local", 28, kIp6, kAnswer, 0).b);  // one that goes
  assertUnchanged(Packet().record("s3adblock.local", 28, kIp6).b);
}

void test_a_component_that_does_it_itself() {
  assertUnchanged(address().at(12, 47, {0xC0, 12, 0, 1, 0x40}, kAdditional).b);
  assertUnchanged(run(address().b));  // and never twice
}

void test_other_names() {
  for (const char* name : {"s3adblock-2.local", "s3adblock.lan", "s3adblock.local.lan", "a.s3adblock.local",
                           "local", "_http._tcp.local"})
    assertUnchanged(Packet().record(name, 1, kIp).b);
  // An IPv6 address or NSEC of another name says nothing about ours.
  assertAdded(address().record("other.local", 28, kIp6).record("other.local", 47, {0}).b, 12);
}

void test_service_records_alone() {
  Packet p;
  p.record("_http._tcp.local", 12, {0}).record("x._http._tcp.local", 33, {0, 0, 0, 0, 0, 80, 0});
  assertUnchanged(p.b);
  assertUnchanged(Packet().record("s3adblock.local", 16, {0}).b);
  assertUnchanged(Packet().b);
}

void test_a_strange_address_record() {
  assertUnchanged(Packet().record("s3adblock.local", 1, {1, 2, 3}).b);
  assertUnchanged(Packet().record("s3adblock.local", 1, kIp, kAnswer, 120, 3).b);
}

void test_a_host_name_that_can_not_be() {
  for (const char* host : {"", "s3adblock.local", "."}) assertUnchanged(address().b, host);
  assertUnchanged(address().b, nullptr);
  const std::string longest(63, 'a');
  assertAdded(Packet().record(longest + ".local", 1, kIp).b, 12, longest.c_str());
  assertUnchanged(address().b, (longest + "a").c_str());
}

void test_cut_off_or_wrong_counts() {
  Packet p;
  p.question("s3adblock.local", 28).record("s3adblock.local", 1, kIp).at(12, 16, {0}, kAdditional);
  assertAdded(p.b, 12 + 17 + 4);
  for (size_t n = 1; n < p.b.size(); n++)
    assertUnchanged(Bytes(p.b.begin(), p.b.begin() + static_cast<long>(n)));
  Bytes more = p.b;
  more.push_back(0);
  assertUnchanged(more);
  for (size_t at : {4, 6, 8, 10}) {
    Bytes b = p.b;
    b[at + 1]++;
    assertUnchanged(b);
  }
}

void test_a_full_counter() {
  Packet p = address();
  for (int i = 0; i < 0xFFFF; i++) {
    p.b.push_back(0);
    put16(p.b, 16);
    put16(p.b, 1);
    put32(p.b, 1);
    put16(p.b, 0);
  }
  p.b[10] = p.b[11] = 0xFF;
  assertUnchanged(p.b);
}

void test_a_name_that_loops() {
  Packet p = address();
  p.at(p.b.size(), 1, kIp);
  assertAdded(p.b, 12);  // not our name, and its record can be read
  Packet q;
  q.at(12, 1, kIp);
  assertUnchanged(q.b);
}

void test_random_damage() {
  FakeRandom rnd;
  Packet p;
  p.question("s3adblock.local", 255).record("s3adblock.local", 1, kIp).at(12, 16, {0}, kAdditional);
  for (int i = 0; i < 20000; i++) {
    Bytes b = p.b;
    const uint32_t changes = 1 + (rnd.next32() >> 8) % 4;
    for (uint32_t k = 0; k < changes; k++)
      b[(rnd.next32() >> 8) % b.size()] = static_cast<uint8_t>((rnd.next32() >> 8));
    (void)run(b);  // the sanitizers and run() check the rest
  }
}

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_exact_bytes);
  RUN_TEST(test_a_reply_that_repeats_the_question);
  RUN_TEST(test_compressed_names);
  RUN_TEST(test_the_address_next_to_service_records);
  RUN_TEST(test_the_case_of_the_name_does_not_matter);
  RUN_TEST(test_room);
  RUN_TEST(test_a_name_out_of_reach_of_a_pointer);
  RUN_TEST(test_only_plain_replies);
  RUN_TEST(test_a_goodbye);
  RUN_TEST(test_an_ipv6_address_anywhere);
  RUN_TEST(test_a_component_that_does_it_itself);
  RUN_TEST(test_other_names);
  RUN_TEST(test_service_records_alone);
  RUN_TEST(test_a_strange_address_record);
  RUN_TEST(test_a_host_name_that_can_not_be);
  RUN_TEST(test_cut_off_or_wrong_counts);
  RUN_TEST(test_a_full_counter);
  RUN_TEST(test_a_name_that_loops);
  RUN_TEST(test_random_damage);
  return UNITY_END();
}

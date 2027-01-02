// Tests for diag/metrics: what GET /metrics and GET /api/summary answer to whoever has the read-only
// key. metrics.inc and summary.inc are whole answers; tools/test_home_assistant.py reads the same files
// and checks them against docs/HOME_ASSISTANT.md.

#include <unity.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "config/config.h"
#include "diag/metrics.h"
#include "util/json.h"

using diag::MetricsInput;
using upstream::HealthState;

static const char kMetrics[] =
#include "metrics.inc"
    ;
static const char kSummary[] =
#include "summary.inc"
    ;

namespace {

struct Example {
  MetricsInput in;
  upstream::UpstreamStatus up[2];

  Example() {
    diag::HealthInput& h = in.health;
    h.uptimeS = 93784;
    h.entries = 181442;
    h.inMemory = h.updateAttempted = h.lastUpdateOk = h.timeSynced = h.encryptedHealthy = true;
    h.lastSuccessUnix = 1798662000;
    h.nowUnix = 1798700000;
    h.heapBlock = 90112;
    h.heapMin = 113000;
    h.heapFree = 140000;
    h.psramFree = 2000000;
    h.rssi = -58;
    h.queries = 61768;
    h.blocked = 15534;
    h.cached = 26560;
    h.forwarded = 17913;
    h.servfail = 12;
    h.udpDropped = 3;
    h.rateLimited = 40;
    h.answerMsAvg = 8.25;
    h.answerSamples = 256;
    h.upstreamMsAvg = 28.4;
    h.upstreamSamples = 100;
    h.cacheEntries = 900;
    h.socketsUsed = 9;
    h.fsKnown = h.tempKnown = true;
    h.fsUsedPct = 34;
    h.fsFreeBytes = 5000000;
    h.tempC = 47.29999924F;  // the sensor's float
    h.wifiReconnects = 2;
    h.bootCount = 12;
    h.crashCount = 1;
    in.tcp = 120;
    in.local = 1500;
    in.rewritten = 30;
    in.byProfile = 220;
    in.invalid = 4;
    in.stale = 75;
    in.sendFailed = 1;
    up[0].name = "cloudflare-dot";
    up[0].authenticated = true;
    up[0].state = HealthState::kUp;
    up[0].stats.ok = 17800;
    up[0].stats.failed = 5;
    up[1].name = "quad9-dot";
    up[1].authenticated = true;
    up[1].state = HealthState::kDown;
    up[1].stats.ok = 101;
    up[1].stats.failed = 7;
    in.upstreams = up;
    in.upstreamCount = 2;
  }
};

std::string metrics(const MetricsInput& in, const char* version = "1.0.0", const char* build = "a1b2c3d") {
  static char buf[diag::kMetricsCap];
  const size_t n = diag::writeMetrics(in, version, build, buf, sizeof(buf));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_size_t(strlen(buf), n);
  return buf;
}

std::string summary(const diag::HealthInput& in, const diag::HourTotals* today,
                    const char* version = "1.0.0") {
  char buf[diag::kSummaryCap];
  const size_t n = diag::writeSummaryJson(in, today, version, buf, sizeof(buf));
  TEST_ASSERT_TRUE(n > 0);
  TEST_ASSERT_EQUAL_size_t(strlen(buf), n);
  return buf;
}

// "name{labels}" -> value. Fails on a series that is there twice, or without HELP and TYPE before it.
std::map<std::string, std::string> parse(const std::string& text) {
  TEST_ASSERT_EQUAL('\n', text.back());
  std::map<std::string, std::string> all;
  std::set<std::string> families;
  std::string family, type;
  std::istringstream lines(text);
  for (std::string line; std::getline(lines, line);) {
    if (line.rfind("# HELP ", 0) == 0) {
      family = line.substr(7, line.find(' ', 7) - 7);
      TEST_ASSERT_TRUE_MESSAGE(families.insert(family).second, line.c_str());
      type.clear();
    } else if (line.rfind("# TYPE ", 0) == 0) {
      TEST_ASSERT_EQUAL_STRING(family.c_str(), line.substr(7, line.find(' ', 7) - 7).c_str());
      type = line.substr(line.rfind(' ') + 1);
      const bool total = family.size() > 6 && family.compare(family.size() - 6, 6, "_total") == 0;
      TEST_ASSERT_EQUAL_STRING_MESSAGE(total ? "counter" : "gauge", type.c_str(), line.c_str());
    } else {
      TEST_ASSERT_FALSE_MESSAGE(type.empty(), line.c_str());
      const size_t space = line.rfind(' ');
      const std::string series = line.substr(0, space);
      TEST_ASSERT_EQUAL_STRING(family.c_str(), series.substr(0, series.find('{')).c_str());
      TEST_ASSERT_TRUE_MESSAGE(all.emplace(series, line.substr(space + 1)).second, line.c_str());
    }
  }
  return all;
}

void test_metrics_of_a_board() {
  TEST_ASSERT_EQUAL_STRING(kMetrics + 1, metrics(Example().in).c_str());
  const auto all = parse(kMetrics + 1);
  TEST_ASSERT_EQUAL_STRING("61768", all.at("adblock_dns_queries_total").c_str());
  TEST_ASSERT_EQUAL_STRING("1798662000", all.at("adblock_blocklist_updated_timestamp_seconds").c_str());
  TEST_ASSERT_EQUAL_STRING("0", all.at("adblock_upstream_up{upstream=\"quad9-dot\"}").c_str());
}

void test_summary_of_a_board() {
  diag::HourTotals today;
  today.n = 47300;
  today.b = 11819;
  TEST_ASSERT_EQUAL_STRING(kSummary + 1, (summary(Example().in.health, &today) + "\n").c_str());
}

void test_what_is_not_known_is_left_out() {
  Example e;
  diag::HealthInput& h = e.in.health;
  h.answerSamples = h.upstreamSamples = 0;
  h.fsKnown = h.tempKnown = false;
  h.lastSuccessUnix = 0;
  e.in.upstreamCount = 0;
  const auto all = parse(metrics(e.in));
  for (const char* name : {"dns_answer_seconds", "dns_upstream_answer_seconds", "storage_used_ratio",
                           "temperature_celsius", "blocklist_updated_timestamp_seconds"})
    TEST_ASSERT_EQUAL_size_t_MESSAGE(0, all.count(std::string("adblock_") + name), name);
  h.tempKnown = true;
  h.tempC = NAN;
  TEST_ASSERT_EQUAL_size_t(0, parse(metrics(e.in)).count("adblock_temperature_celsius"));
  const std::string s = summary(h, nullptr);
  for (const char* part : {"\"today\":null", "\"answerMs\":null", "\"updated\":null", "\"tempC\":null"})
    TEST_ASSERT_NOT_NULL_MESSAGE(strstr(s.c_str(), part), part);
}

void test_no_lookups_yet_is_no_division_by_zero() {
  const diag::HourTotals none;
  TEST_ASSERT_NOT_NULL(strstr(summary(Example().in.health, &none).c_str(),
                              "\"today\":{\"queries\":0,\"blocked\":0,\"blockedPct\":0.0}"));
}

void test_issues_are_those_of_the_health_check() {
  Example e;
  auto all = parse(metrics(e.in));
  TEST_ASSERT_EQUAL_STRING("1", all.at("adblock_healthy").c_str());
  e.in.health.blockingOn = false;
  e.in.health.entries = 0;
  all = parse(metrics(e.in));
  TEST_ASSERT_EQUAL_STRING("0", all.at("adblock_healthy").c_str());
  size_t raised = 0;
  for (size_t i = 0; i < diag::kHealthIssueCount; i++)  // each one always has a series
    raised +=
        all.at(std::string("adblock_issue{code=\"") + diag::healthIssueCode(1u << i) + "\"}") == "1" ? 1 : 0;
  TEST_ASSERT_EQUAL_size_t(2, raised);
  const std::string s = summary(e.in.health, nullptr);
  TEST_ASSERT_NOT_NULL(strstr(s.c_str(), "\"ok\":false,\"issues\":[\"blocking_off\",\"blocklist_empty\"]"));
}

// Everything as long as it can get, with every upstream there can be.
void test_the_longest_answers_fit() {
  Example e;
  diag::HealthInput& h = e.in.health;
  h.uptimeS = h.entries = h.heapMin = h.heapFree = h.psramFree = h.queries = h.blocked = UINT32_MAX;
  h.forwarded = h.cached = h.servfail = h.udpDropped = h.rateLimited = h.cacheEntries = UINT32_MAX;
  h.wifiReconnects = h.bootCount = h.crashCount = h.socketsUsed = h.droppedRise = UINT32_MAX;
  e.in.stale = e.in.tcp = e.in.local = e.in.rewritten = e.in.byProfile = e.in.invalid = e.in.sendFailed =
      UINT32_MAX;
  h.heapBlock = 1;
  h.rssi = INT32_MIN;
  h.wifiWeak = true;
  h.answerMsAvg = h.upstreamMsAvg = 1.2345678e9;
  h.lastSuccessUnix = 1;
  h.fsFreeBytes = 0;
  h.tempC = 123456.789;
  h.blockingOn = h.inMemory = h.lastUpdateOk = h.encryptedHealthy = h.livenessOk = h.storageOk = false;
  h.dnsRunning = false;
  h.plainFallback = h.otaRolledBack = h.rulesSkipped = h.rulesIncomplete = h.profilesIncomplete = true;
  h.bansIncomplete = h.rewritesIncomplete = h.followStale = true;
  h.resetCause = diag::ResetCause::kPanic;
  upstream::UpstreamStatus ups[upstream::Forwarder::kMaxUpstreams];
  char names[upstream::Forwarder::kMaxUpstreams][sizeof(config::Endpoint::name)];
  for (size_t i = 0; i < upstream::Forwarder::kMaxUpstreams; i++) {
    memset(names[i], 'a' + static_cast<int>(i), sizeof(names[i]) - 1);
    names[i][sizeof(names[i]) - 1] = 0;
    ups[i].name = names[i];
    ups[i].stats.ok = ups[i].stats.failed = UINT32_MAX;
  }
  e.in.upstreams = ups;
  e.in.upstreamCount = upstream::Forwarder::kMaxUpstreams;
  const std::string longest(100, 'v');
  parse(metrics(e.in, longest.c_str(), longest.c_str()));
  diag::HourTotals today;
  today.n = 1;
  today.b = UINT32_MAX;
  summary(h, &today, longest.c_str());
}

void test_a_buffer_too_small_is_an_error() {
  char small[64];
  TEST_ASSERT_EQUAL_size_t(0, diag::writeMetrics(Example().in, "1", "b", small, sizeof(small)));
  TEST_ASSERT_EQUAL_size_t(0,
                           diag::writeSummaryJson(Example().in.health, nullptr, "1", small, sizeof(small)));
  TEST_ASSERT_EQUAL_size_t(0, diag::writeMetrics(Example().in, "1", "b", nullptr, 0));
}

// The names of the upstreams are the only text that comes from the settings: a DNS server of the
// owner's own is "custom", its name (which can hold an account) and address stay out.
void test_an_own_dns_server_is_not_named() {
  config::AppConfig c;
  c.primary = config::Provider::kCustom;
  c.dohFallback = c.plainFallback = c.customDoh = true;
  snprintf(c.customName, sizeof(c.customName), "secret42.dns.example");
  snprintf(c.customIp, sizeof(c.customIp), "203.0.113.7");
  snprintf(c.customIp2, sizeof(c.customIp2), "203.0.113.8");
  config::Endpoint ends[upstream::Forwarder::kMaxUpstreams];
  const size_t n = config::buildChain(c, ends, upstream::Forwarder::kMaxUpstreams);
  TEST_ASSERT_GREATER_THAN(4, n);
  upstream::UpstreamStatus ups[upstream::Forwarder::kMaxUpstreams];
  for (size_t i = 0; i < n; i++) ups[i].name = ends[i].name;
  Example e;
  e.in.upstreams = ups;
  e.in.upstreamCount = n;
  e.in.health.lastResult = "https://user:pass@example.com/list";
  const std::string text = metrics(e.in, "192.168.1.20", "aa:bb:cc") + summary(e.in.health, nullptr);
  parse(metrics(e.in));  // no two series are the same
  TEST_ASSERT_NOT_NULL(strstr(text.c_str(), "upstream=\"custom-dot\""));
  for (const char* bad : {"secret42", "example", "203.0.113", "user", "pass@", "aa:bb"})
    TEST_ASSERT_NULL_MESSAGE(strstr(text.c_str(), bad), bad);
}

// Every label and every text there is: a new one has to be allowed here.
void test_only_known_labels_and_keys() {
  for (const auto& s : parse(kMetrics + 1)) {
    const size_t at = s.first.find('{');
    if (at == std::string::npos) continue;
    const std::string label = s.first.substr(at + 1, s.first.find('=') - at - 1);
    TEST_ASSERT_TRUE_MESSAGE(label == "version" || label == "code" || label == "upstream", s.first.c_str());
  }
  std::string keys;
  util::JsonReader r(kSummary + 1, strlen(kSummary + 1));
  TEST_ASSERT_TRUE(r.beginObject());
  for (char key[32]; r.nextKey(key, sizeof(key));) {
    keys += std::string(key) + " ";
    if (r.peek() != util::JsonReader::Type::kObject) {
      TEST_ASSERT_TRUE(r.skipValue());
      continue;
    }
    TEST_ASSERT_TRUE(r.beginObject());
    for (char sub[32]; r.nextKey(sub, sizeof(sub));) {
      keys += std::string(".") + sub + " ";
      TEST_ASSERT_TRUE(r.skipValue());
    }
  }
  TEST_ASSERT_TRUE_MESSAGE(r.ok() && r.atEnd(), r.error());
  TEST_ASSERT_EQUAL_STRING(
      "ok issues version uptimeS blocking today .queries .blocked .blockedPct sinceStart .queries .blocked "
      ".cached .forwarded .failed answerMs encrypted blocklist .names .updateOk .updated wifiDbm tempC ",
      keys.c_str());
}

}  // namespace

void setUp() {}
void tearDown() {}

int main(int argc, char** argv) {
  if (argc > 1) {  // writes the .inc files again: .pio/build/native/program metrics (or summary)
    diag::HourTotals today;
    today.n = 47300;
    today.b = 11819;
    const bool all = !strcmp(argv[1], "metrics");
    const std::string text = all ? metrics(Example().in) : summary(Example().in.health, &today) + "\n";
    printf("R\"TEXT(\n%s)TEXT\"\n", text.c_str());
    return 0;
  }
  UNITY_BEGIN();
  RUN_TEST(test_metrics_of_a_board);
  RUN_TEST(test_summary_of_a_board);
  RUN_TEST(test_what_is_not_known_is_left_out);
  RUN_TEST(test_no_lookups_yet_is_no_division_by_zero);
  RUN_TEST(test_issues_are_those_of_the_health_check);
  RUN_TEST(test_the_longest_answers_fit);
  RUN_TEST(test_a_buffer_too_small_is_an_error);
  RUN_TEST(test_an_own_dns_server_is_not_named);
  RUN_TEST(test_only_known_labels_and_keys);
  return UNITY_END();
}

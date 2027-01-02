#include "tasks/dns_service.h"

#include <esp_task_wdt.h>
#include <esp_timer.h>

#include <cerrno>
#include <cstring>
#include <initializer_list>
#include <new>

#include "platform/udp_mailbox.h"
#include "util/bytes.h"
#include "util/net.h"
#include "util/send_deadline.h"

namespace app {

using hal::LogLevel;

namespace {

constexpr const char* kTag = "dns";
constexpr uint32_t kStartWorker = 1;
constexpr uint32_t kAbortWorker = 2;

// Latency timestamps (GET /api/health): low 32 bits of esp_timer, compared by unsigned
// difference (micros wrap after 71 min, longer than any query lives).
uint32_t nowUs() {
  return static_cast<uint32_t>(esp_timer_get_time());
}
uint32_t nowMs32() {
  return static_cast<uint32_t>(esp_timer_get_time() / 1000);
}
constexpr int kIoPriority = 10;
constexpr int kUpstreamPriority = 8;
constexpr int kTcpPriority = 5;
constexpr uint32_t kIoStack = 6144;
constexpr uint32_t kTcpStack = 6144;
constexpr uint32_t kUpstreamStack = 12288;  // TLS handshake needs headroom
constexpr int kDnsCore = 1;
constexpr int kTcpCore = 0;
// After a full batch dns_io yields for one tick: under a steady flood it never
// blocked in select(), so dns_up (prio 8) and everything below it on core 1 starved
// until a watchdog reset the board (audit 2026-11).
constexpr int kMaxDatagramsPerWake = 16;
constexpr int kMaxSubmissionsPerPoll = 4;
// TCP abuse limits (one LAN client must not be able to starve everyone else):
constexpr uint32_t kTcpWriteTimeoutMs = 500;   // per send(): a client that doesn't read is dropped
constexpr uint32_t kTcpWriteBudgetMs = 1000;   // per reply: one that reads a trickle is too
constexpr uint32_t kTcpPartialFrameMs = 2000;  // slow-loris: a frame must arrive quickly
constexpr uint8_t kTcpMaxInFlightPerConn = 4;  // pipelined queries awaiting upstream
constexpr uint8_t kTcpMaxInFlightTotal = 8;    // share of the pending pool for all TCP
// Looked up through each upstream by startUpstreamTest(): reserved by RFC 2606, so it
// always resolves and is never on a blocklist.
constexpr const char* kUpstreamTestName = "example.com";

// Only answer the LAN (util::isPrivateIpv4): never an open resolver.
bool isPrivateSource(const struct sockaddr_in& a) {
  return util::isPrivateIpv4(ntohl(a.sin_addr.s_addr));
}

void drainSocket(int fd) {
  uint8_t drain[16];
  // Wake sockets are only hints; the reply queues are drained regardless.
  for (int i = 0; i < kMaxDatagramsPerWake; ++i)
    if (recv(fd, drain, sizeof(drain), MSG_DONTWAIT) <= 0) break;
}

}  // namespace

DnsService::DnsService(const DnsServiceConfig& cfg, dns::IQueryPolicy& policy, const hal::IClock& clock,
                       hal::IRandom& random, hal::ILogger& log, upstream::ITransport* const* transports,
                       size_t transportCount)
    : cfg_(cfg),
      policy_(policy),
      clock_(clock),
      random_(random),
      log_(log),
      transports_(transports),
      transportCount_(transportCount) {
  if (cfg_.pendingSlots > upstream::Forwarder::kMaxInFlight)
    cfg_.pendingSlots = upstream::Forwarder::kMaxInFlight;
  udpInFlight_ =
      clients::InFlightLimiter(cfg_.pendingPerClient ? cfg_.pendingPerClient : cfg_.pendingSlots / 2,
                               static_cast<uint16_t>(cfg_.pendingSlots / 4));  // reserve for others
  if (cfg_.tcpMaxConns > sizeof(tcp_) / sizeof(tcp_[0])) cfg_.tcpMaxConns = sizeof(tcp_) / sizeof(tcp_[0]);
  if (cfg_.replyCap < dns::kMaxUdpPayload) cfg_.replyCap = dns::kMaxUdpPayload;
  if (cfg_.replyCap > upstream::Forwarder::kMaxAnswer) cfg_.replyCap = upstream::Forwarder::kMaxAnswer;
  memset(&udpWakeAddr_, 0, sizeof(udpWakeAddr_));
  memset(&tcpWakeAddr_, 0, sizeof(tcpWakeAddr_));
}

bool DnsService::createWakePair(int& rxFd, struct sockaddr_in& addr) {
  rxFd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = 0;  // ephemeral
  socklen_t len = sizeof(addr);
  return rxFd >= 0 && bind(rxFd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0 &&
         getsockname(rxFd, reinterpret_cast<struct sockaddr*>(&addr), &len) == 0;
}

// Only called before workers have been released. Failed attempts leave no live
// queues, sockets or PSRAM allocations behind for the next attempt.
void DnsService::releaseStartupResources() {
  for (int* fd : {&udpFd_, &wakeTxFd_, &udpWakeRxFd_, &tcpListenFd_, &tcpWakeRxFd_}) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
  }
  for (QueueHandle_t* q : {&freeQ_, &upQ_, &udpReplyQ_, &tcpReplyQ_}) {
    if (*q) vQueueDelete(*q);
    *q = nullptr;
  }
  if (forwarder_) {
    forwarder_->~Forwarder();
    platform::LargeFree{}(forwarder_);
    forwarder_ = nullptr;
  }
  if (cache_) {
    cache_->~ResponseCache();
    platform::LargeFree{}(cache_);
    cache_ = nullptr;
  }
  if (pool_) {
    for (uint16_t i = 0; i < cfg_.pendingSlots; ++i) pool_[i].~Pending();
    pool_ = nullptr;
  }
  replyMemory_.reset();
  poolMemory_.reset();
  cacheMemory_.reset();
}

bool DnsService::start(bool allowUdpOnly) {
  if (running()) return true;
  if (!cacheMutex_.ensure() || !snapshotMutex_.ensure()) {
    log_.log(LogLevel::kError, kTag, "cannot allocate DNS mutexes");
    return false;
  }
  // Workers wait for an explicit start notification before touching any resources.
  // On failure they receive an abort notification and delete themselves without
  // subscribing to the watchdog or using the queues/sockets being cleaned up.
  TaskHandle_t io = nullptr, up = nullptr, tcp = nullptr;
  const auto fail = [&]() {
    for (TaskHandle_t task : {io, up, tcp})
      if (task) xTaskNotify(task, kAbortWorker, eSetValueWithOverwrite);
    releaseStartupResources();
    return false;
  };
  // Large, long-lived allocations happen once per successful startup (PSRAM).
  cacheMemory_ = platform::makeLargeBuffer(cache::ResponseCache::requiredBytes(cfg_.cache));
  poolMemory_ = platform::makeLargeBuffer(sizeof(Pending) * cfg_.pendingSlots);
  replyMemory_ = platform::makeLargeBuffer(cfg_.replyCap * (cfg_.pendingSlots + 1));
  void* fwdMemory = platform::allocLarge(sizeof(upstream::Forwarder));
  void* cacheObj = platform::allocLarge(sizeof(cache::ResponseCache));
  if (!cacheMemory_ || !poolMemory_ || !replyMemory_ || !fwdMemory || !cacheObj) {
    platform::LargeFree{}(fwdMemory);
    platform::LargeFree{}(cacheObj);
    log_.log(LogLevel::kError, kTag, "out of memory for cache/pool");
    return fail();
  }
  cache_ = new (cacheObj) cache::ResponseCache(cfg_.cache, cacheMemory_.get(), clock_);
  forwarder_ = new (fwdMemory)
      upstream::Forwarder(cfg_.forwarder, transports_, transportCount_, clock_, random_, log_, *this);
  pool_ = reinterpret_cast<Pending*>(poolMemory_.get());
  for (uint16_t i = 0; i < cfg_.pendingSlots; i++) {
    new (&pool_[i]) Pending();
    pool_[i].reply = replyMemory_.get() + cfg_.replyCap * i;
  }
  upScratch_ = replyMemory_.get() + cfg_.replyCap * cfg_.pendingSlots;

  freeQ_ = xQueueCreate(cfg_.pendingSlots, sizeof(uint16_t));
  upQ_ = xQueueCreate(cfg_.pendingSlots, sizeof(uint16_t));
  udpReplyQ_ = xQueueCreate(cfg_.pendingSlots, sizeof(uint16_t));
  tcpReplyQ_ = xQueueCreate(cfg_.pendingSlots, sizeof(uint16_t));
  if (!freeQ_ || !upQ_ || !udpReplyQ_ || !tcpReplyQ_) {
    log_.log(LogLevel::kError, kTag, "cannot allocate DNS queues");
    return fail();
  }
  for (uint16_t i = 0; i < cfg_.pendingSlots; i++) xQueueSend(freeQ_, &i, 0);

  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(cfg_.port);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  udpFd_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (udpFd_ >= 0 && !platform::growUdpMailbox(udpFd_))
    log_.log(LogLevel::kWarn, kTag, "UDP receive queue stays small: lookups can get lost in bursts");
  if (udpFd_ < 0 || bind(udpFd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
    log_.log(LogLevel::kError, kTag, "cannot bind UDP port %u", cfg_.port);
    return fail();
  }
  wakeTxFd_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (wakeTxFd_ < 0 || !createWakePair(udpWakeRxFd_, udpWakeAddr_)) {
    log_.log(LogLevel::kError, kTag, "cannot create wake socket");
    return fail();
  }
  bool tcpReady = cfg_.tcpEnabled;
  const auto disableTcp = [&]() {
    if (tcpListenFd_ >= 0) close(tcpListenFd_);
    if (tcpWakeRxFd_ >= 0) close(tcpWakeRxFd_);
    tcpWakeRxFd_ = -1;
    tcpListenFd_ = -1;
    tcpReady = false;
    log_.log(LogLevel::kWarn, kTag, "TCP/53 unavailable; UDP only");
  };
  if (tcpReady) {
    // Backlog 1: every queued connection holds an lwIP netconn (16 in all, §11).
    tcpListenFd_ = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    if (tcpListenFd_ >= 0) setsockopt(tcpListenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (tcpListenFd_ < 0 ||
        bind(tcpListenFd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0 ||
        listen(tcpListenFd_, 1) != 0 || !createWakePair(tcpWakeRxFd_, tcpWakeAddr_)) {
      if (!allowUdpOnly) {
        log_.log(LogLevel::kWarn, kTag, "TCP/53 unavailable; will retry");
        return fail();
      }
      disableTcp();
    }
  }

  if (xTaskCreatePinnedToCore(ioTaskEntry, "dns_io", kIoStack, this, kIoPriority, &io, kDnsCore) != pdPASS ||
      xTaskCreatePinnedToCore(upstreamTaskEntry, "dns_up", kUpstreamStack, this, kUpstreamPriority, &up,
                              kDnsCore) != pdPASS) {
    log_.log(LogLevel::kError, kTag, "cannot start DNS tasks");
    return fail();
  }
  if (tcpReady && xTaskCreatePinnedToCore(tcpTaskEntry, "dns_tcp", kTcpStack, this, kTcpPriority, &tcp,
                                          kTcpCore) != pdPASS) {
    if (!allowUdpOnly) {
      log_.log(LogLevel::kError, kTag, "cannot start TCP DNS task; will retry");
      return fail();
    }
    disableTcp();
  }
  if (cfg_.liveness) cfg_.liveness->arm(cfg_.livenessId);
  running_.store(true);
  for (TaskHandle_t task : {io, up, tcp})
    if (task) xTaskNotify(task, kStartWorker, eSetValueWithOverwrite);
  log_.log(LogLevel::kInfo, kTag, "listening on UDP%s %u (%u upstreams, %u-entry cache)",
           tcpReady ? "+TCP" : "", cfg_.port, static_cast<unsigned>(transportCount_),
           static_cast<unsigned>(cfg_.cache.maxEntries));
  return true;
}

void DnsService::ioTaskEntry(void* self) {
  if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == kStartWorker) static_cast<DnsService*>(self)->ioLoop();
  vTaskDelete(nullptr);
}
void DnsService::tcpTaskEntry(void* self) {
  if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == kStartWorker) static_cast<DnsService*>(self)->tcpLoop();
  vTaskDelete(nullptr);
}
void DnsService::upstreamTaskEntry(void* self) {
  if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == kStartWorker) static_cast<DnsService*>(self)->upstreamLoop();
  vTaskDelete(nullptr);
}

// --------------------------------------------------------------------------------
// Shared pipeline (dns_io and dns_tcp)

size_t DnsService::logged(const dns::Query& q, const ClientRef& client, diag::QueryOutcome planned,
                          const uint8_t* reply, size_t len, dns::Rcode sent,
                          const dns::AnswerVerdict* refused) {
  uint8_t rcode = 0;
  const diag::QueryOutcome outcome = diag::finalOutcome(planned, reply, len, rcode);
  if (sent != dns::Rcode::kNoError) rcode = static_cast<uint8_t>(sent);
  const uint32_t us = nowUs() - client.arrivalUs;
  const uint32_t ip = client.addr.sin_addr.s_addr;
  if (cfg_.queryLog)
    cfg_.queryLog->record(ip, q.qname, q.qnameLen, q.qtype, outcome, rcode, us / 1000, client.reason,
                          refused ? refused->target : nullptr, refused ? refused->targetLen : 0);
  if (cfg_.history) cfg_.history->record(ip, q.qname, q.qnameLen, outcome, us, client.reason);
  return len;
}

size_t DnsService::refuse(const dns::Query& q, ClientRef& client, const dns::AnswerVerdict& v, uint8_t* out,
                          size_t cap) {
  stats_.blocked++;
  if (v.why == dns::AnswerVerdict::Why::kHome) {
    stats_.rebind++;
    client.reason = diag::QueryReason::kRebind;
  } else if (v.why == dns::AnswerVerdict::Why::kNoAddress) {
    client.reason = diag::QueryReason::kNoAddress;
  } else {
    stats_.disguised++;
    if (v.byProfile) stats_.limited++;
    client.reason = v.byProfile ? diag::QueryReason::kProfile : diag::QueryReason::kCname;
  }
  dns::BlockedReplyOptions opt;
  opt.ttl = cfg_.blockedTtl < client.maxTtl ? cfg_.blockedTtl : client.maxTtl;
  return dns::buildRefusedReply(q, v, opt, out, cap);
}

size_t DnsService::processQuery(const uint8_t* pkt, size_t len, const ClientRef& from, Work& work,
                                uint8_t* out, size_t outCap, bool* forwarded) {
  if (forwarded) *forwarded = false;
  work.uncounted = false;
  ClientRef client = from;
  dns::Query q;
  const bool lan = isPrivateSource(client.addr);
  const dns::ParseStatus st = lan ? dns::parseQuery(pkt, len, q) : dns::ParseStatus::kDrop;
  // "Is it working?" (ARCHITECTURE.md §5.10): before the policy, so that it also works while
  // blocking is paused or the client banned, and not a query for any counter or the log.
  if (st == dns::ParseStatus::kOk && cfg_.check && cfg_.check->inZone(q)) {
    work.uncounted = true;
    return cfg_.check->answer(q, client.addr.sin_addr.s_addr, client.origin == Origin::kTcp, out, outCap);
  }
  stats_.queries++;
  if (client.origin == Origin::kTcp) stats_.tcpQueries++;
  dns::Rcode errorRcode = dns::Rcode::kNoError;
  switch (st) {
    case dns::ParseStatus::kOk: break;
    case dns::ParseStatus::kDrop: stats_.dropped++; return 0;
    case dns::ParseStatus::kFormErr: errorRcode = dns::Rcode::kFormErr; break;
    case dns::ParseStatus::kNotImp: errorRcode = dns::Rcode::kNotImp; break;
    case dns::ParseStatus::kRefused: errorRcode = dns::Rcode::kRefused; break;
    case dns::ParseStatus::kBadVers: errorRcode = dns::Rcode::kBadVers; break;
  }
  if (st == dns::ParseStatus::kOk && q.qtype == dns::kTypeAny) errorRcode = dns::Rcode::kNotImp;
  if (errorRcode != dns::Rcode::kNoError) {
    stats_.errors++;
    const size_t n = dns::buildErrorReply(q, errorRcode, out, outCap);
    if (dns::wellFormed(st)) logged(q, client, diag::QueryOutcome::kFailed, out, n, errorRcode);
    return n;
  }

  // Local names never leave the device; a private-use name can have a rewrite.
  const dns::QueryPlan plan =
      dns::planQuery(policy_, q, client.addr.sin_addr.s_addr, cfg_.local, work.rewrite);
  switch (plan.local) {
    case dns::LocalAnswer::kLocalhost: {
      static const uint8_t v4[4] = {127, 0, 0, 1};
      static const uint8_t v6[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
      stats_.local++;
      return logged(q, client, diag::QueryOutcome::kLocal, out,
                    dns::buildAddressReply(q, v4, v6, cfg_.localTtl, out, outCap));
    }
    case dns::LocalAnswer::kNxDomain:
      stats_.local++;
      return logged(q, client, diag::QueryOutcome::kLocal, out,
                    dns::buildNegativeReply(q, dns::Rcode::kNxDomain, cfg_.localTtl, out, outCap));
    case dns::LocalAnswer::kNoData:
      stats_.local++;
      return logged(q, client, diag::QueryOutcome::kLocal, out,
                    dns::buildNegativeReply(q, dns::Rcode::kNoError, cfg_.localTtl, out, outCap));
    case dns::LocalAnswer::kNone: break;
  }

  const dns::PolicyAction action = plan.action;
  client.maxTtl = plan.maxTtl;
  if (plan.byProfile)
    client.reason =
        action == dns::PolicyAction::kPause ? diag::QueryReason::kClosed : diag::QueryReason::kProfile;
  if (action == dns::PolicyAction::kRewrite) return processRewrite(q, client, work, out, outCap, forwarded);
  if (action != dns::PolicyAction::kForward) {
    const bool ban = action == dns::PolicyAction::kBan;
    dns::BlockedReplyOptions opt;
    opt.ttl = dns::blockedReplyTtl(plan, cfg_.blockedTtl);
    opt.ede = ban ? dns::kEdeFiltered : dns::kEdeBlocked;
    stats_.blocked++;
    if (ban) stats_.rateLimited++;
    if (plan.byProfile) stats_.limited++;
    const size_t n = action == dns::PolicyAction::kRefuse
                         ? dns::buildNegativeReply(q, dns::Rcode::kNxDomain, opt.ttl, out, outCap)
                         : dns::buildBlockedReply(q, opt, out, outCap);
    return logged(q, client, ban ? diag::QueryOutcome::kBanned : diag::QueryOutcome::kBlocked, out, n);
  }

  // Cache hit: only answers from authenticated upstreams are cached, so AD may pass.
  size_t n;
  cache::ResponseCache::KeyHash cacheKey;
  {
    platform::LockGuard g(cacheMutex_);
    n = cache_->lookup(q, work.scratch, work.scratchCap, &cacheKey);
  }
  if (n) {
    // The answer is everybody's, this decision only this reply's: nothing of it is kept.
    if (policy_.refuses(q, client.addr.sin_addr.s_addr, work.scratch, n, work.verdict)) {
      n = refuse(q, client, work.verdict, out, outCap);
      return logged(q, client, diag::QueryOutcome::kBlocked, out, n, dns::Rcode::kNoError, &work.verdict);
    }
    dns::ClientReplyOptions co;
    co.authenticatedUpstream = cfg_.passAd;  // only authenticated answers are cached
    co.maxTtl = client.maxTtl;
    co.sizeLimit = sizeLimit(q, client, outCap);
    stats_.cacheHits++;
    return logged(q, client, diag::QueryOutcome::kCached, out,
                  dns::finalizeForClient(work.scratch, n, q, co, out, outCap));
  }
  if (outage_.open()) {
    n = staleReply(q, cacheKey, client, nullptr, nullptr, work.scratch, work.scratchCap, work.verdict, out,
                   outCap);
    if (n) {
      refreshInBackground(q, cacheKey, client);
      return n;
    }
  }
  return forward(q, cacheKey, client, nullptr, nullptr, out, outCap, forwarded);
}

// A DNS rewrite (ARCHITECTURE.md §5.7): answered locally, or the alias target's records
// from the cache / upstream wrapped in the CNAME chain.
size_t DnsService::processRewrite(const dns::Query& q, const ClientRef& client, Work& work, uint8_t* out,
                                  size_t outCap, bool* forwarded) {
  stats_.rewritten++;
  const dns::RewriteAnswer& rw = work.rewrite;
  const size_t limit = sizeLimit(q, client, outCap);
  const auto done = [&](size_t len) { return logged(q, client, diag::QueryOutcome::kRewritten, out, len); };
  const auto gaveUp = [&]() {
    stats_.servfail++;
    return logged(q, client, diag::QueryOutcome::kFailed, out,
                  dns::buildErrorReply(q, dns::Rcode::kServFail, out, outCap));
  };
  if (rw.end == dns::RewriteAnswer::End::kLoop) return gaveUp();
  if (!rw.forwards() || q.qtype == dns::kTypeCname) {
    stats_.local++;
    return done(dns::buildRewriteReply(q, rw, nullptr, 0, limit, out, outCap));
  }
  if (!dns::rewriteTargetQuery(q, rw, work.target)) return gaveUp();
  size_t n;
  // A private-use target without a rewrite of its own doesn't leak either.
  if (dns::classifyPrivateName(work.target, cfg_.local) != dns::LocalAnswer::kNone) {
    stats_.local++;
    n = dns::buildNegativeReply(work.target, dns::Rcode::kNxDomain, cfg_.localTtl, work.scratch,
                                work.scratchCap);
    return done(dns::buildRewriteReply(q, rw, work.scratch, n, limit, out, outCap));
  }
  cache::ResponseCache::KeyHash cacheKey;
  {
    platform::LockGuard g(cacheMutex_);
    n = cache_->lookup(work.target, work.scratch, work.scratchCap, &cacheKey);
  }
  if (n) {
    stats_.cacheHits++;
    return done(dns::buildRewriteReply(q, rw, work.scratch, n, limit, out, outCap));
  }
  if (outage_.open()) {
    n = staleReply(work.target, cacheKey, client, &q, &rw, work.scratch, work.scratchCap, work.verdict, out,
                   outCap);
    if (n) {
      refreshInBackground(work.target, cacheKey, client);
      return n;
    }
  }
  return forward(work.target, cacheKey, client, &q, &rw, out, outCap, forwarded);
}

size_t DnsService::staleReply(const dns::Query& q, const cache::ResponseCache::KeyHash& cacheKey,
                              ClientRef client, const dns::Query* rewriteOf,
                              const dns::RewriteAnswer* rewrite, uint8_t* scratch, size_t scratchCap,
                              dns::AnswerVerdict& verdict, uint8_t* out, size_t outCap) {
  bool stale = false;  // false: another lookup got a fresh one meanwhile
  size_t n;
  {
    platform::LockGuard g(cacheMutex_);
    n = cache_->lookupStale(q, scratch, scratchCap, stale, &cacheKey);
  }
  if (!n) return 0;
  const dns::Query& cq = rewriteOf ? *rewriteOf : q;  // what the client asked
  const size_t limit = sizeLimit(cq, client, outCap);
  // As for every answer: with the rules of now. The owner chose the target of a rewrite.
  if (!rewriteOf && policy_.refuses(q, client.addr.sin_addr.s_addr, scratch, n, verdict)) {
    n = refuse(q, client, verdict, out, outCap);
    return logged(q, client, diag::QueryOutcome::kBlocked, out, n, dns::Rcode::kNoError, &verdict);
  }
  if (rewriteOf) {
    n = dns::buildRewriteReply(cq, *rewrite, scratch, n, limit, out, outCap, stale);
  } else {
    dns::ClientReplyOptions co;
    co.authenticatedUpstream = cfg_.passAd;  // only authenticated answers are cached
    co.maxTtl = client.maxTtl;
    co.sizeLimit = limit;
    co.stale = stale;
    n = dns::finalizeForClient(scratch, n, q, co, out, outCap);
  }
  if (!n) return 0;
  stats_.cacheHits++;
  if (stale) {
    stats_.stale++;
    client.reason = diag::QueryReason::kStale;
  }
  return logged(cq, client, rewriteOf ? diag::QueryOutcome::kRewritten : diag::QueryOutcome::kCached, out, n);
}

void DnsService::refreshInBackground(const dns::Query& q, const cache::ResponseCache::KeyHash& cacheKey,
                                     const ClientRef& client) {
  if (!outage_.takeRefresh()) return;
  uint16_t idx;
  if (xQueueReceive(freeQ_, &idx, 0) != pdTRUE) {
    outage_.refreshDone();
    return;
  }
  Pending& p = pool_[idx];
  p.q = q;
  p.cacheKey = cacheKey;
  p.client = client;  // for its time of arrival
  p.replyLen = 0;
  p.forwardUs = nowUs();
  p.refresh = true;
  p.rewritten = false;
  if (xQueueSend(upQ_, &idx, 0) != pdTRUE) {
    xQueueSend(freeQ_, &idx, 0);
    outage_.refreshDone();
  }
}

size_t DnsService::forward(const dns::Query& q, cache::ResponseCache::KeyHash cacheKey,
                           const ClientRef& client, const dns::Query* rewriteOf,
                           const dns::RewriteAnswer* rewrite, uint8_t* out, size_t outCap, bool* forwarded) {
  const dns::Query& replyTo = rewriteOf ? *rewriteOf : q;  // what the client asked
  const auto refused = [&]() {
    return logged(replyTo, client, diag::QueryOutcome::kFailed, out,
                  dns::buildErrorReply(replyTo, dns::Rcode::kServFail, out, outCap));
  };
  // UDP clients get at most their share of the pool (TCP has per-connection limits).
  const bool udp = client.origin == Origin::kUdp;
  if (udp && !udpInFlight_.tryAcquire(client.addr.sin_addr.s_addr, uxQueueMessagesWaiting(freeQ_))) {
    stats_.servfail++;
    stats_.rateLimited++;
    return refused();
  }
  uint16_t idx;
  if (xQueueReceive(freeQ_, &idx, 0) != pdTRUE) {
    if (udp) udpInFlight_.release(client.addr.sin_addr.s_addr);
    stats_.servfail++;
    return refused();
  }
  Pending& p = pool_[idx];
  p.q = q;
  p.cacheKey = cacheKey;
  p.client = client;
  p.replyLen = 0;
  p.forwardUs = nowUs();
  p.refresh = false;
  p.rewritten = rewriteOf != nullptr;
  if (p.rewritten) {
    p.clientQ = *rewriteOf;
    p.rewrite = *rewrite;
  }
  if (xQueueSend(upQ_, &idx, 0) != pdTRUE) {
    xQueueSend(freeQ_, &idx, 0);
    if (udp) udpInFlight_.release(client.addr.sin_addr.s_addr);
    stats_.servfail++;
    return refused();
  }
  stats_.forwarded++;
  if (forwarded) *forwarded = true;
  return 0;
}

// --------------------------------------------------------------------------------
// dns_io task: UDP/53

void DnsService::sendUdp(const uint8_t* msg, size_t len, const struct sockaddr_in& to) {
  if (sendto(udpFd_, msg, len, 0, reinterpret_cast<const struct sockaddr*>(&to), sizeof(to)) < 0)
    stats_.sendFailed++;
}

void DnsService::ioLoop() {
  esp_task_wdt_add(nullptr);
  const int maxFd = (udpFd_ > udpWakeRxFd_ ? udpFd_ : udpWakeRxFd_) + 1;
  while (true) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(udpFd_, &rfds);
    FD_SET(udpWakeRxFd_, &rfds);
    struct timeval tv = {1, 0};  // wake at least once a second for the watchdog
    const int ready = select(maxFd, &rfds, nullptr, nullptr, &tv);
    esp_task_wdt_reset();
    if (ready < 0) continue;

    if (FD_ISSET(udpWakeRxFd_, &rfds)) drainSocket(udpWakeRxFd_);
    uint16_t idx;
    while (xQueueReceive(udpReplyQ_, &idx, 0) == pdTRUE) {
      Pending& p = pool_[idx];
      if (p.replyLen) {
        sendUdp(p.reply, p.replyLen, p.client.addr);
        recordAnswer(p.client.arrivalUs);
      }
      udpInFlight_.release(p.client.addr.sin_addr.s_addr);
      xQueueSend(freeQ_, &idx, 0);
    }

    if (!FD_ISSET(udpFd_, &rfds)) continue;
    int handled = 0;
    for (; handled < kMaxDatagramsPerWake; handled++) {
      ClientRef c;
      socklen_t fromLen = sizeof(c.addr);
      const int n = recvfrom(udpFd_, udpRx_, sizeof(udpRx_), MSG_DONTWAIT,
                             reinterpret_cast<struct sockaddr*>(&c.addr), &fromLen);
      if (n <= 0) break;
      c.arrivalUs = nowUs();
      const size_t r = processQuery(udpRx_, static_cast<size_t>(n), c, udpWork_, udpOut_, sizeof(udpOut_));
      if (r) {
        sendUdp(udpOut_, r, c.addr);
        if (!udpWork_.uncounted) recordAnswer(c.arrivalUs);
      }
    }
    if (handled == kMaxDatagramsPerWake) vTaskDelay(1);  // more waiting: let core 1's other tasks run
  }
}

// --------------------------------------------------------------------------------
// dns_tcp task: TCP/53 (RFC 7766), length-prefixed, pipelined queries allowed

void DnsService::tcpClose(uint8_t i) {
  if (tcp_[i].fd >= 0) close(tcp_[i].fd);
  tcp_[i].fd = -1;
  tcp_[i].rxLen = 0;
  tcp_[i].partialSince = 0;
  tcp_[i].inFlight = 0;
  tcp_[i].gen++;  // late replies for this connection are discarded
}

bool DnsService::tcpWrite(uint8_t i, const uint8_t* msg, size_t len) {
  if (tcp_[i].fd < 0 || len + 2 > sizeof(tcpOut_)) return false;
  util::writeU16Be(tcpOut_, static_cast<uint16_t>(len));
  if (msg != tcpOut_ + 2) memmove(tcpOut_ + 2, msg, len);
  // Each send() is bounded by SO_SNDTIMEO, the whole reply by kTcpWriteBudgetMs, so
  // one reply holds dns_tcp for at most ~1.5 s; feeding first keeps several in a row
  // (pipelined queries, a drained reply queue) inside the 5 s watchdog.
  esp_task_wdt_reset();
  const int fd = tcp_[i].fd;
  const util::SendResult r = util::sendAllWithDeadline(
      len + 2, kTcpWriteBudgetMs, clock_,
      [&](size_t off, size_t n) { return static_cast<long>(send(fd, tcpOut_ + off, n, 0)); });
  if (!r.complete) {
    tcpClose(i);
    return false;
  }
  tcp_[i].lastMs = clock_.monotonicMs();
  return true;
}

void DnsService::tcpAccept() {
  struct sockaddr_in peer;
  socklen_t len = sizeof(peer);
  const int fd = accept(tcpListenFd_, reinterpret_cast<struct sockaddr*>(&peer), &len);
  if (fd < 0) return;
  if (!isPrivateSource(peer)) {
    close(fd);
    stats_.dropped++;
    return;
  }
  uint8_t slot = 0xFF;
  for (uint8_t i = 0; i < cfg_.tcpMaxConns; i++)
    if (tcp_[i].fd < 0) {
      slot = i;
      break;
    }
  if (slot == 0xFF) {
    // Full: evict the least recently active connection rather than refusing, so no
    // client can hold every slot by sending a query just before the idle timeout.
    slot = 0;
    for (uint8_t i = 1; i < cfg_.tcpMaxConns; i++)
      if (tcp_[i].lastMs < tcp_[slot].lastMs) slot = i;
    tcpClose(slot);
  }
  struct timeval tv = {kTcpWriteTimeoutMs / 1000, (kTcpWriteTimeoutMs % 1000) * 1000};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  tcp_[slot].fd = fd;
  tcp_[slot].peer = peer;
  tcp_[slot].rxLen = 0;
  tcp_[slot].partialSince = 0;
  tcp_[slot].inFlight = 0;
  tcp_[slot].lastMs = clock_.monotonicMs();
}

void DnsService::tcpRead(uint8_t i) {
  TcpConn& c = tcp_[i];
  const int n = recv(c.fd, c.rx + c.rxLen, sizeof(c.rx) - c.rxLen, MSG_DONTWAIT);
  if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
  if (n <= 0) {
    tcpClose(i);
    return;
  }
  c.rxLen += static_cast<size_t>(n);
  tcpProcessBuffered(i);
}

void DnsService::tcpProcessBuffered(uint8_t i) {
  TcpConn& c = tcp_[i];
  while (c.fd >= 0 && c.rxLen >= 2) {
    if (c.inFlight >= kTcpMaxInFlightPerConn || tcpPending_ >= kTcpMaxInFlightTotal)
      break;  // stop until replies drain (the connection is not selected meanwhile)
    const size_t msgLen = util::readU16Be(c.rx);
    if (msgLen < dns::kHeaderSize || msgLen + 2 > sizeof(c.rx)) {
      stats_.dropped++;
      tcpClose(i);  // malformed or oversized query: drop the connection
      return;
    }
    if (c.rxLen < msgLen + 2) break;
    ClientRef ref;
    ref.origin = Origin::kTcp;
    ref.addr = c.peer;
    ref.conn = i;
    ref.connGen = c.gen;
    ref.arrivalUs = nowUs();
    bool forwarded = false;
    const size_t r =
        processQuery(c.rx + 2, msgLen, ref, tcpWork_, tcpOut_ + 2, sizeof(tcpOut_) - 2, &forwarded);
    memmove(c.rx, c.rx + 2 + msgLen, c.rxLen - 2 - msgLen);
    c.rxLen -= 2 + msgLen;
    c.lastMs = clock_.monotonicMs();  // only complete queries count as activity
    if (forwarded) {
      c.inFlight++;
      tcpPending_++;
    }
    if (r && tcpWrite(i, tcpOut_ + 2, r) && !tcpWork_.uncounted) recordAnswer(ref.arrivalUs);
  }
  if (c.fd >= 0) c.partialSince = c.rxLen ? (c.partialSince ? c.partialSince : clock_.monotonicMs()) : 0;
}

void DnsService::tcpLoop() {
  esp_task_wdt_add(nullptr);
  while (true) {
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(tcpListenFd_, &rfds);
    FD_SET(tcpWakeRxFd_, &rfds);
    int maxFd = tcpListenFd_ > tcpWakeRxFd_ ? tcpListenFd_ : tcpWakeRxFd_;
    const bool poolFull = tcpPending_ >= kTcpMaxInFlightTotal;
    for (uint8_t i = 0; i < cfg_.tcpMaxConns; i++)
      if (tcp_[i].fd >= 0 && !poolFull && tcp_[i].inFlight < kTcpMaxInFlightPerConn &&
          tcp_[i].rxLen < sizeof(tcp_[i].rx)) {
        FD_SET(tcp_[i].fd, &rfds);
        if (tcp_[i].fd > maxFd) maxFd = tcp_[i].fd;
      }
    struct timeval tv = {1, 0};
    const int ready = select(maxFd + 1, &rfds, nullptr, nullptr, &tv);
    esp_task_wdt_reset();
    if (ready < 0) continue;

    if (FD_ISSET(tcpWakeRxFd_, &rfds)) drainSocket(tcpWakeRxFd_);
    uint16_t idx;
    while (xQueueReceive(tcpReplyQ_, &idx, 0) == pdTRUE) {
      Pending& p = pool_[idx];
      const uint8_t i = p.client.conn;
      if (tcpPending_) tcpPending_--;  // counted until dequeued, even if the connection closed
      if (tcp_[i].fd >= 0 && tcp_[i].gen == p.client.connGen) {
        if (tcp_[i].inFlight) tcp_[i].inFlight--;
        if (p.replyLen && tcpWrite(i, p.reply, p.replyLen)) recordAnswer(p.client.arrivalUs);
      }
      xQueueSend(freeQ_, &idx, 0);
    }
    // Queries left buffered while a connection was at its in-flight limit.
    for (uint8_t i = 0; i < cfg_.tcpMaxConns; i++)
      if (tcp_[i].fd >= 0 && tcp_[i].rxLen >= 2 && tcp_[i].inFlight < kTcpMaxInFlightPerConn)
        tcpProcessBuffered(i);
    for (uint8_t i = 0; i < cfg_.tcpMaxConns; i++)
      if (tcp_[i].fd >= 0 && FD_ISSET(tcp_[i].fd, &rfds) && tcpPending_ < kTcpMaxInFlightTotal &&
          tcp_[i].inFlight < kTcpMaxInFlightPerConn && tcp_[i].rxLen < sizeof(tcp_[i].rx))
        tcpRead(i);
    // Finish the old ready set before accepting a new socket that may reuse an fd.
    if (FD_ISSET(tcpListenFd_, &rfds)) tcpAccept();

    const uint64_t now = clock_.monotonicMs();
    for (uint8_t i = 0; i < cfg_.tcpMaxConns; i++) {
      // Upstream answers (or SERVFAILs) within ForwarderConfig::maxAgeMs plus the connects
      // that are running then: about 7 s without internet, below the idle limit (10 s). So
      // in-flight queries don't exempt a connection from these deadlines.
      if (tcp_[i].fd < 0) continue;
      if (now - tcp_[i].lastMs >= cfg_.tcpIdleMs ||
          (tcp_[i].partialSince && now - tcp_[i].partialSince >= kTcpPartialFrameMs))
        tcpClose(i);
    }
  }
}

// --------------------------------------------------------------------------------
// dns_up task

void DnsService::completeSlot(uint16_t idx) {
  const bool tcp = pool_[idx].client.origin == Origin::kTcp;
  xQueueSend(tcp ? tcpReplyQ_ : udpReplyQ_, &idx, portMAX_DELAY);  // capacity == pool size
  const uint8_t one = 1;
  const struct sockaddr_in& to = tcp ? tcpWakeAddr_ : udpWakeAddr_;
  sendto(wakeTxFd_, &one, 1, 0, reinterpret_cast<const struct sockaddr*>(&to), sizeof(to));
}

void DnsService::finishRefresh(uint16_t idx) {
  xQueueSend(freeQ_, &idx, 0);  // capacity == pool size
  outage_.refreshDone();
}

void DnsService::onAnswer(uint32_t token, const dns::Query& q, const uint8_t* answer, size_t len,
                          const dns::ResponseInfo& info, bool authenticated) {
  Pending& p = pool_[token];
  if (authenticated) upstreamRing_.record(nowMs32(), nowUs() - p.forwardUs);
  // Cache only answers that came over a verified encrypted channel.
  if (authenticated) {
    platform::LockGuard g(cacheMutex_);
    cache_->insert(p.q, answer, len, info, &p.cacheKey);
  }
  if (p.refresh) return finishRefresh(static_cast<uint16_t>(token));
  const dns::Query& cq = p.rewritten ? p.clientQ : q;  // what the client asked
  const size_t limit = sizeLimit(cq, p.client, cfg_.replyCap);
  diag::QueryOutcome outcome = p.rewritten ? diag::QueryOutcome::kRewritten : diag::QueryOutcome::kForwarded;
  // With the rules of now, not of when it was sent on. The owner chose the target of a rewrite.
  const bool refused =
      !p.rewritten && policy_.refuses(q, p.client.addr.sin_addr.s_addr, answer, len, upVerdict_);
  if (refused) {
    outcome = diag::QueryOutcome::kBlocked;
    p.replyLen = static_cast<uint16_t>(refuse(q, p.client, upVerdict_, p.reply, cfg_.replyCap));
  } else if (p.rewritten) {
    // The alias target's answer, wrapped in the CNAME chain for the client's name.
    p.replyLen = static_cast<uint16_t>(
        dns::buildRewriteReply(cq, p.rewrite, answer, len, limit, p.reply, cfg_.replyCap));
  } else {
    dns::ClientReplyOptions co;
    co.authenticatedUpstream = authenticated && cfg_.passAd;
    co.maxTtl = p.client.maxTtl;
    co.sizeLimit = limit;
    p.replyLen = static_cast<uint16_t>(dns::finalizeForClient(answer, len, q, co, p.reply, cfg_.replyCap));
  }
  if (p.replyLen == 0) {
    outcome = diag::QueryOutcome::kFailed;
    stats_.servfail++;
    p.replyLen =
        static_cast<uint16_t>(dns::buildErrorReply(cq, dns::Rcode::kServFail, p.reply, cfg_.replyCap));
  }
  // Before the slot is handed over.
  logged(cq, p.client, outcome, p.reply, p.replyLen, dns::Rcode::kNoError, refused ? &upVerdict_ : nullptr);
  completeSlot(static_cast<uint16_t>(token));
}

void DnsService::onFailure(uint32_t token, const dns::Query& q, upstream::Failure why) {
  Pending& p = pool_[token];
  if (p.refresh) return finishRefresh(static_cast<uint16_t>(token));
  size_t n = 0;
  // Nobody answered: the last answer known is better than none (RFC 8767). An error that an upstream
  // sent comes through onAnswer() and stays one: it may say that DNSSEC failed for the name.
  if (why == upstream::Failure::kNoAnswer && outage_.enabled())
    n = staleReply(p.q, p.cacheKey, p.client, p.rewritten ? &p.clientQ : nullptr, &p.rewrite, upScratch_,
                   cfg_.replyCap, upVerdict_, p.reply, cfg_.replyCap);
  if (!n) {
    stats_.servfail++;
    const dns::Query& cq = p.rewritten ? p.clientQ : q;  // echo the client's own question
    n = dns::buildErrorReply(cq, dns::Rcode::kServFail, p.reply, cfg_.replyCap);
    logged(cq, p.client, diag::QueryOutcome::kFailed, p.reply, n);
  }
  p.replyLen = static_cast<uint16_t>(n);
  completeSlot(static_cast<uint16_t>(token));
}

void DnsService::noteOutage() {
  outage_.update(forwarder_->unreachable(upstream::OutageGate::kEvidenceMs));
}

void DnsService::publishSnapshot() {
  UpstreamSnapshot s;
  s.count = forwarder_->upstreamCount();
  s.plainFallback = forwarder_->plainFallbackActive();
  s.testing = forwarder_->probing() || testRequested_.load();
  for (size_t i = 0; i < s.count; i++) {
    s.status[i] = forwarder_->upstreamStatus(i);
    s.totalOk += s.status[i].stats.ok;
  }
  platform::LockGuard g(snapshotMutex_);
  snapshot_ = s;
}

void DnsService::upstreamLoop() {
  esp_task_wdt_add(nullptr);
  while (true) {
    // Block on new work when idle; just poll the queue while queries are in flight.
    uint16_t idx;
    if (testRequested_.load()) {
      dns::Query q;
      if (dns::makeSelfQuery(kUpstreamTestName, dns::kTypeA, q)) forwarder_->startProbe(q);
      testRequested_.store(false);
      publishSnapshot();  // show "testing" right away
    }
    const bool busy = forwarder_->inFlight() > 0 || forwarder_->probing();
    TickType_t wait = busy ? 0 : pdMS_TO_TICKS(1000);
    // A continuous stream of arrivals must not starve reads or deadline checks.
    const uint64_t batchStart = clock_.monotonicMs();
    for (int i = 0; i < kMaxSubmissionsPerPoll && xQueueReceive(upQ_, &idx, wait) == pdTRUE; ++i) {
      wait = 0;
      // With its time in the queue: the connects of others may have held it up for seconds.
      const uint32_t ageMs = (nowUs() - pool_[idx].client.arrivalUs) / 1000;
      if (!forwarder_->submit(idx, pool_[idx].q, ageMs))
        onFailure(idx, pool_[idx].q, upstream::Failure::kNoAnswer);
      noteOutage();
      // Each submit() may block up to ForwarderConfig::maxBlockingMs (one connect to
      // an unreachable upstream), so feed per query: draining several queued queries
      // before one feed exceeded the 5 s watchdog and crash-looped the board while
      // the primary upstream was down (found on hardware, 2026-10-15).
      esp_task_wdt_reset();
      if (cfg_.liveness) cfg_.liveness->beat(cfg_.livenessId);
      if (clock_.monotonicMs() - batchStart >= 20) break;
    }
    // Poll between batches, but do not sleep while submissions are queued.
    const bool queued = uxQueueMessagesWaiting(upQ_) > 0;
    forwarder_->poll(!queued && (forwarder_->inFlight() > 0 || forwarder_->probing()) ? 10 : 0);
    noteOutage();
    esp_task_wdt_reset();
    if (cfg_.liveness) cfg_.liveness->beat(cfg_.livenessId);
#ifdef ADBLOCK_SELFTEST
    if (cfg_.selftestHang && cfg_.selftestHang->load() == 1)
      while (true) {  // an I/O livelock: the hardware watchdog stays fed
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(100));
      }
    if (cfg_.selftestHang && cfg_.selftestHang->load() == 2)
      while (true) vTaskDelay(pdMS_TO_TICKS(100));  // a plain hang: hardware watchdog
#endif

    const uint64_t now = clock_.monotonicMs();
    if (now - lastSnapshotMs_ >= 500) {
      lastSnapshotMs_ = now;
      publishSnapshot();
    }
  }
}

// --------------------------------------------------------------------------------
// Read-side API (web/maintenance tasks)

DnsStats DnsService::stats() const {
  DnsStats s;
  s.queries = stats_.queries.load();
  s.tcpQueries = stats_.tcpQueries.load();
  s.blocked = stats_.blocked.load();
  s.local = stats_.local.load();
  s.cacheHits = stats_.cacheHits.load();
  s.stale = stats_.stale.load();
  s.forwarded = stats_.forwarded.load();
  s.servfail = stats_.servfail.load();
  s.errors = stats_.errors.load();
  s.dropped = stats_.dropped.load();
  s.rewritten = stats_.rewritten.load();
  s.limited = stats_.limited.load();
  s.disguised = stats_.disguised.load();
  s.rebind = stats_.rebind.load();
  s.rateLimited = stats_.rateLimited.load();
  s.sendFailed = stats_.sendFailed.load();
  return s;
}

UpstreamSnapshot DnsService::upstreams() const {
  if (!running()) return {};
  platform::LockGuard g(snapshotMutex_);
  UpstreamSnapshot s = snapshot_;
  // The snapshot can be ~1 s old: a test asked for just now is already "testing".
  if (testRequested_.load()) s.testing = true;
  return s;
}

void DnsService::recordAnswer(uint32_t arrivalUs) {
  answerRing_.record(nowMs32(), nowUs() - arrivalUs);  // unsigned: survives the 71-min wrap
}

DnsLatency DnsService::latency() const {
  DnsLatency l;
  const uint32_t now = nowMs32();
  l.answer = answerRing_.average(now, diag::kAnswerWindowMs);
  l.upstream = upstreamRing_.average(now, diag::kAnswerWindowMs);
  return l;
}

cache::CacheStats DnsService::cacheStats() {
  if (!running()) return {};
  platform::LockGuard g(cacheMutex_);
  return cache_->stats();
}

size_t DnsService::peekCache(const dns::Query& q, uint8_t* out, size_t cap) {
  if (!running()) return 0;
  platform::LockGuard g(cacheMutex_);
  // What a query would get now.
  bool stale;
  return outage_.open() ? cache_->lookupStale(q, out, cap, stale) : cache_->peek(q, out, cap);
}

bool DnsService::startUpstreamTest() {
  if (!running()) return false;
  if (upstreams().testing) return false;
  bool expected = false;
  return testRequested_.compare_exchange_strong(expected, true);
}

void DnsService::flushCache() {
  if (!running()) return;
  platform::LockGuard g(cacheMutex_);
  cache_->clear();
}

}  // namespace app

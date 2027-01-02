#include "upstream/forwarder.h"

#include <algorithm>

namespace upstream {

using hal::LogLevel;

namespace {
constexpr const char* kTag = "up";
constexpr const char* kHealthCheckName = "example.com";

size_t encryptedOrAll(ITransport* const* t, size_t count) {
  size_t n = 0;
  for (size_t i = 0; i < count; i++) n += t[i]->authenticated() ? 1 : 0;
  return n ? n : count;
}
}  // namespace

const char* probeResultName(ProbeResult r) {
  switch (r) {
    case ProbeResult::kNone: return "none";
    case ProbeResult::kPending: return "pending";
    case ProbeResult::kOk: return "ok";
    case ProbeResult::kConnectFailed: return "connect failed";
    case ProbeResult::kSendFailed: return "send failed";
    case ProbeResult::kClosed: return "connection closed";
    case ProbeResult::kTimeout: return "timeout";
    case ProbeResult::kBadReply: return "bad reply";
  }
  return "?";
}

Forwarder::Forwarder(const ForwarderConfig& cfg, ITransport* const* transports, size_t count,
                     const hal::IClock& clock, hal::IRandom& random, hal::ILogger& log, IForwarderSink& sink)
    : cfg_(cfg),
      count_(count > kMaxUpstreams ? kMaxUpstreams : count),
      clock_(clock),
      random_(random),
      log_(log),
      sink_(sink),
      detector_(encryptedOrAll(transports, count_)) {
  for (size_t i = 0; i < count_; i++) {
    transports_[i] = transports[i];
    health_[i] = UpstreamHealth(cfg.health);
  }
}

size_t Forwarder::inFlight() const {
  size_t n = 0;
  for (const Slot& s : slots_) n += s.used ? 1 : 0;
  return n;
}

UpstreamStatus Forwarder::upstreamStatus(size_t i) const {
  UpstreamStatus st;
  if (i >= count_) return st;
  st.name = transports_[i]->name();
  st.kind = transports_[i]->kind();
  st.authenticated = transports_[i]->authenticated();
  st.connected = transports_[i]->connected();
  st.state = health_[i].state();
  st.backoffMs = health_[i].backoffMs();
  st.retryDue = st.state == HealthState::kDown && health_[i].available(clock_.monotonicMs());
  st.stats = health_[i].stats();
  st.probe = probe_[i];
  return st;
}

void Forwarder::recordSuccess(int u, uint32_t latencyMs) {
  const HealthState before = health_[u].state();
  health_[u].onSuccess(latencyMs);
  if (before != HealthState::kUp)
    log_.log(LogLevel::kInfo, kTag, "%s: %s -> up (%u ms)", transports_[u]->name(), healthStateName(before),
             static_cast<unsigned>(latencyMs));
  if (outage_) {
    // First answer after every upstream was down: the failures were most likely our own
    // connection, so don't leave the others "down" on stale evidence.
    outage_ = false;
    for (size_t i = 0; i < count_; i++)
      if (static_cast<int>(i) != u && health_[i].state() != HealthState::kUp) {
        health_[i].reset();
        dohSilences_[i] = 0;
      }
    log_.log(LogLevel::kInfo, kTag, "connectivity restored via %s: other upstreams back to unknown",
             transports_[u]->name());
  }
  if (plainActive_ && transports_[u]->authenticated()) {
    plainActive_ = false;
    plainMisses_ = kPlainMisses;
    // Plain upstreams are only used during fallback: whatever state they were left in
    // ("up" or "down") would otherwise be shown forever. Not in use: "unknown".
    for (size_t i = 0; i < count_; i++)
      if (!transports_[i]->authenticated()) health_[i].reset();
    log_.log(LogLevel::kInfo, kTag, "encrypted upstream %s restored; plain DNS fallback off",
             transports_[u]->name());
  }
}

void Forwarder::recordFailure(int u, bool confirmed) {
  // A plain upstream is only judged while plain fallback is in use: outside it, a failure
  // is a leftover (e.g. a query from an outage timing out after recovery).
  if (!transports_[u]->authenticated() && !plainActive_) return;
  const uint64_t now = clock_.monotonicMs();
  const HealthState before = health_[u].state();
  dohSilences_[u] = 0;
  health_[u].onFailure(now, random_.next32(), confirmed);
  if (usableDown()) detector_.onAllDown(now);
  const bool everythingDown = allDown();
  // Cap first, so the log below shows the real retry delay. Every upstream down: our
  // own internet is the likely cause. Every encrypted one down while plain DNS still
  // works: queries go out in plaintext, so get back to encrypted DNS quickly.
  const bool encryptedDown = !everythingDown && encryptedAllFailing();
  if (everythingDown || encryptedDown)
    for (size_t i = 0; i < count_; i++)
      if (everythingDown || transports_[i]->authenticated()) health_[i].capBackoff(now, cfg_.outageProbeMs);
  const HealthState after = health_[u].state();
  if (after != before)
    log_.log(after == HealthState::kDown ? LogLevel::kWarn : LogLevel::kInfo, kTag,
             "%s: %s -> %s (retry in %u ms)", transports_[u]->name(), healthStateName(before),
             healthStateName(after), static_cast<unsigned>(health_[u].backoffMs()));
  if (everythingDown && !outage_) {
    outage_ = true;
    log_.log(LogLevel::kWarn, kTag,
             "every upstream is failing: internet connection down? retrying every %u s",
             static_cast<unsigned>(cfg_.outageProbeMs / 1000));
  }
}

void Forwarder::blameSilence(int u, uint64_t sentMs, uint64_t now) {
  if (lastReplyMs_[u] > sentMs) return;
  // A retry already in Probing must decide the circuit breaker even if DoH
  // never delivers an HTTP response.
  if (transports_[u]->kind() == TransportKind::kDoH && health_[u].state() == HealthState::kProbing) {
    recordFailure(u);
    return;
  }
  if (now < nextBlameMs_[u]) return;
  nextBlameMs_[u] = now + cfg_.hedgeAfterMs;
  // We close abandoned HTTP exchanges ourselves, so a late reply can never clear
  // their silence. Confirm repeated silence with an independent, longer query
  // before allowing it to drive DoH Down.
  if (transports_[u]->kind() == TransportKind::kDoH) {
    const HealthState before = health_[u].state();
    health_[u].onSlow();
    if (before != HealthState::kDown && dohSilences_[u] < cfg_.health.failuresToDown) ++dohSilences_[u];
    if (health_[u].state() != before)
      log_.log(LogLevel::kInfo, kTag, "%s: %s -> degraded (slow response)", transports_[u]->name(),
               healthStateName(before));
    return;
  }
  detector_.onSilence(u, now);  // not for DoH: driveProbe() has a check of its own for that
  recordFailure(u);
}

bool Forwarder::encryptedAllFailing() const {
  bool any = false;
  for (size_t i = 0; i < count_; i++) {
    if (!transports_[i]->authenticated()) continue;
    any = true;
    const HealthState st = health_[i].state();
    if (st != HealthState::kDown && st != HealthState::kProbing) return false;
  }
  return any;
}

bool Forwarder::allDown() const {
  for (size_t i = 0; i < count_; i++) {
    const HealthState st = health_[i].state();
    if (st != HealthState::kDown && st != HealthState::kProbing) return false;
  }
  return count_ > 0;
}

bool Forwarder::usableDown() const {
  bool any = false;
  for (size_t i = 0; i < count_; i++) {
    if (!transports_[i]->authenticated() && !cfg_.allowPlainFallback) continue;
    any = true;
    const HealthState st = health_[i].state();
    if (st != HealthState::kDown && st != HealthState::kProbing) return false;
  }
  return any;
}

bool Forwarder::allEncryptedDown(uint64_t now) const {
  for (size_t i = 0; i < count_; i++)
    if (transports_[i]->authenticated() && health_[i].available(now)) return false;
  return true;
}

bool Forwarder::busy(int u) const {
  for (const Slot& s : slots_)
    if (s.used && !s.needsSend && s.upstream == u) return true;
  return false;
}

bool Forwarder::mayConnect(const Slot& s, int u, uint64_t now) const {
  return s.probe || transports_[u]->connected() || transports_[u]->kind() == TransportKind::kUdp ||
         now < s.connectByMs;
}

bool Forwarder::roomToConnect(int u, bool makeRoom) {
  if (transports_[u]->connected() || transports_[u]->kind() == TransportKind::kUdp) return true;
  uint32_t open = 0;
  int idlest = -1;
  for (size_t i = 0; i < count_; i++) {
    const int v = static_cast<int>(i);
    if (transports_[i]->kind() == TransportKind::kUdp || !transports_[i]->connected()) continue;
    open++;
    if (!busy(v) && (idlest < 0 || lastActivityMs_[i] < lastActivityMs_[idlest])) idlest = v;
  }
  if (open < cfg_.maxTlsConnections) return true;
  if (idlest < 0) return false;  // every connection has queries in flight: wait
  if (makeRoom) transports_[idlest]->close();
  return true;
}

int Forwarder::selectUpstream(const Slot& s, uint64_t now, bool waitForCheck) {
  int checking = -1;
  const Slot& check = slots_[kMaxInFlight];
  for (size_t i = 0; i < count_; i++) {
    if ((s.tried >> i) & 1u) continue;
    if (!transports_[i]->authenticated() || !health_[i].available(now)) continue;
    if (check.used && check.healthProbe && check.upstream == static_cast<int>(i)) {
      checking = static_cast<int>(i);
      continue;
    }
    return static_cast<int>(i);
  }
  if (checking >= 0) return waitForCheck ? checking : -1;  // do not leak or hedge to a busy check
  if (!cfg_.allowPlainFallback || !allEncryptedDown(now)) return -1;
  for (size_t i = 0; i < count_; i++) {
    if ((s.tried >> i) & 1u) continue;
    if (!transports_[i]->authenticated() && health_[i].available(now)) {
      if (!plainActive_) {
        plainActive_ = true;
        log_.log(LogLevel::kWarn, kTag,
                 "ALL encrypted upstreams down - using PLAIN DNS via %s (visible to ISP)",
                 transports_[i]->name());
      }
      return static_cast<int>(i);
    }
  }
  return -1;
}

uint16_t Forwarder::freshId(int u) {
  // With <= 32 slots a clash is rare; the bound only guards against a broken RNG.
  uint16_t id = random_.next16();
  for (int attempt = 0; attempt < 64; attempt++) {
    bool clash = false;
    for (const Slot& s : slots_)
      if (s.used && s.upstream == u && s.wireId == id && !s.needsSend) clash = true;
    if (!clash) break;
    id = random_.next16();
  }
  return id;
}

bool Forwarder::submit(uint32_t token, const dns::Query& q, uint32_t ageMs) {
  if (!q.hasQuestion) return false;
  callStartMs_ = clock_.monotonicMs();
  const auto left = [ageMs](uint32_t limit) { return ageMs < limit ? limit - ageMs : 0; };
  for (size_t i = 0; i < kMaxInFlight; i++) {  // the last slot is the probe's
    Slot& s = slots_[i];
    if (s.used) continue;
    const uint64_t now = clock_.monotonicMs();
    s = Slot{};
    s.used = true;
    s.needsSend = true;
    s.token = token;
    s.q = q;
    s.arrivalMs = now;
    s.deadlineMs = now + std::min(cfg_.totalDeadlineMs, left(cfg_.maxAgeMs));
    s.connectByMs = now + left(cfg_.maxConnectAgeMs);
    lastSubmitMs_ = now;
    trySend(s);
    return true;
  }
  return false;
}

void Forwarder::closeAbandoned(const Slot& s) {
  // HTTP/1.1 cannot reuse a stream with an abandoned response still pending.
  // A fully consumed response (even malformed or too big) needs no such close.
  if (!s.needsSend && s.upstream >= 0 && !transports_[s.upstream]->pipelined())
    transports_[s.upstream]->close();
}

void Forwarder::finishFailed(Slot& s, Failure why) {
  const uint32_t token = s.token;
  const dns::Query q = s.q;
  s.used = false;
  if (why == Failure::kNoAnswer) detector_.onLookupFailed();
  sink_.onFailure(token, q, why);
}

void Forwarder::reroute(Slot& s) {
  if (s.upstream >= 0) s.tried |= 1u << s.upstream;
  s.upstream = -1;
  s.needsSend = true;
}

void Forwarder::trySend(Slot& s) {
  while (s.used && s.needsSend) {
    const uint64_t now = clock_.monotonicMs();
    // A previous connect (or waiting behind another query) may have consumed the
    // whole deadline. Do not spend another blocking connect on an expired slot.
    if (now >= s.deadlineMs) {
      if (s.probe)
        finishProbe(s, ProbeResult::kTimeout);
      else
        finishFailed(s);
      return;
    }
    const bool selected = s.upstream < 0;
    if (selected) {
      s.upstream = selectUpstream(s, now);
      if (s.upstream < 0) {
        // Nothing left to try: fail now unless an earlier upstream may still answer.
        finishFailed(s);
        return;
      }
    }
    const int u = s.upstream;
    if (!mayConnect(s, u, now)) {
      reroute(s);  // to one that is connected; none: SERVFAIL now
      continue;
    }
    if (selected) health_[u].beginProbe();
    if (!s.probe && !health_[u].available(now)) {
      reroute(s);  // a queued request may have become ineligible since selection
      continue;
    }
    if (s.healthProbe && !dohSilences_[u]) {
      s.used = false;  // another authenticated answer arrived while waiting
      return;
    }
    const Slot& check = slots_[kMaxInFlight];
    if (!s.probe && check.used && check.healthProbe && check.upstream == u) {
      // Avoid delaying traffic behind the diagnostic when another encrypted
      // resolver is available. If there isn't one, wait rather than leak it.
      if (selectUpstream(s, now, false) >= 0) {
        // Nothing was sent here. Leave DoH untried so a failed alternative
        // can return to it; selection prefers alternatives while the check runs.
        s.upstream = -1;
        continue;
      }
      return;
    }
    ITransport* t = transports_[u];
    if (!t->pipelined() && busy(u)) return;  // DoH: wait for the current request

    if (!t->connected()) {
      // A connect can block for connectTimeoutMs. Only start one if it still fits
      // the blocking budget of this call; otherwise retry on the next poll().
      if (clock_.monotonicMs() - callStartMs_ + cfg_.connectTimeoutMs > cfg_.maxBlockingMs) return;
      if (!roomToConnect(u, true)) return;  // at the TLS limit: retry on the next poll()
      if (t->connect(cfg_.connectTimeoutMs) != IoStatus::kOk) {
        if (t->authenticated()) {
          lastConnectFailMs_ = clock_.monotonicMs();
          detector_.onConnectFailed(u, lastConnectFailMs_);
        } else {
          plainMisses_ = kPlainMisses;  // no packet can be lost here
        }
        if (s.probe) {
          const int32_t err = t->lastError();
          t->close();
          finishProbe(s, ProbeResult::kConnectFailed, err);
          return;
        }
        // TCP failures (no route, blackhole) are routine during an outage; a TLS-stage
        // error (e.g. -0x7F00 out of memory, a bad certificate) is worth seeing.
        if (t->lastError() != 0)
          log_.log(LogLevel::kWarn, kTag, "%s: TLS connect failed (error -0x%04x)", t->name(),
                   static_cast<unsigned>(-t->lastError()));
        t->close();
        recordFailure(u);
        reroute(s);
        continue;
      }
      // A successful handshake can itself outlast the client deadline. Keep
      // the warm connection for the next query, but don't send an expired one.
      lastActivityMs_[u] = clock_.monotonicMs();
      if (t->authenticated()) detector_.onHandshake();
      if (lastActivityMs_[u] >= s.deadlineMs) {
        if (s.probe)
          finishProbe(s, ProbeResult::kTimeout);
        else
          finishFailed(s);
        return;
      }
    }
    s.wireId = freshId(u);
    const size_t n = dns::buildUpstreamQuery(s.q, s.wireId, cfg_.query, txBuf_, sizeof(txBuf_));
    if (n == 0) {
      finishFailed(s);
      return;
    }
    if (t->send(txBuf_, n) != IoStatus::kOk) {
      if (s.healthProbe) {
        // DoH is not pipelined: there are no other outstanding replies.
        t->close();
        finishProbe(s, ProbeResult::kSendFailed);
        return;
      }
      // Closing a pipelined connection loses every outstanding reply, not just
      // the query whose send failed. Reroute all of them without recursion.
      failTransport(u, ProbeResult::kSendFailed);
      continue;
    }
    const uint64_t sent = clock_.monotonicMs();
    s.needsSend = false;
    s.sentMs = sent;
    s.hedgeAtMs = sent + cfg_.hedgeAfterMs;
    // Give the independent check a full response window after TLS setup.
    if (s.healthProbe) s.deadlineMs = sent + cfg_.probeTimeoutMs;
    if (s.outageCheck) s.deadlineMs = sent + cfg_.outageCheckReplyMs;
    s.attempts++;
    lastActivityMs_[u] = sent;
  }
}

void Forwarder::failTransport(int u, ProbeResult probeResult) {
  transports_[u]->close();
  if (!transports_[u]->authenticated()) plainMisses_ = kPlainMisses;
  // A probe alone on the connection doesn't count against its health.
  bool clientQueries = false;
  bool healthCheck = false;
  for (const Slot& s : slots_) {
    if (!s.used || s.upstream != u) continue;
    clientQueries |= !s.probe;
    healthCheck |= s.healthProbe && !s.needsSend;
  }
  if (clientQueries && !healthCheck) {
    detector_.onSilence(u, clock_.monotonicMs());
    recordFailure(u);
  }
  // Reroute everything assigned to it, including queries queued behind a busy DoH
  // connection (needsSend with upstream == u): left alone, each would reconnect to the
  // failed server on its own.
  for (Slot& s : slots_) {
    if (!s.used || s.upstream != u) continue;
    if (s.healthProbe && s.needsSend)
      s.used = false;  // the failed exchange was not the independent check
    else if (s.probe)
      finishProbe(s, probeResult);
    else
      reroute(s);
  }
}

void Forwarder::handleReply(int u, uint8_t* msg, size_t len) {
  if (len < dns::kHeaderSize) return;
  const uint16_t id = static_cast<uint16_t>((msg[0] << 8) | msg[1]);
  Slot* match = nullptr;
  for (Slot& s : slots_) {
    if (s.used && !s.needsSend && s.upstream == u && s.wireId == id &&
        dns::responseMatches(msg, len, id, s.q)) {
      match = &s;
      break;
    }
  }
  if (!match) {
    // Late authenticated replies prove the server is alive, even after a hedge.
    // Unmatched UDP replies may be forged and must not suppress failure detection.
    dns::ResponseInfo late;
    if (transports_[u]->authenticated() && dns::inspectResponse(msg, len, late)) {
      lastReplyMs_[u] = lastActivityMs_[u] = clock_.monotonicMs();
      dohSilences_[u] = 0;
      detector_.onReply();
    }
    log_.log(LogLevel::kDebug, kTag, "%s: ignoring unmatched reply id %u", transports_[u]->name(), id);
    return;
  }
  lastActivityMs_[u] = clock_.monotonicMs();
  dns::ResponseInfo info;
  bool ok = dns::inspectResponse(msg, len, info);
  if (ok && info.hasOpt) {
    const size_t stripped = dns::stripTrailingOpt(msg, len, info);
    ok = stripped != 0 && dns::inspectResponse(msg, stripped, info);
    len = stripped;
  }
  // A matching but malformed packet is not evidence that the upstream is healthy.
  if (ok) {
    lastReplyMs_[u] = clock_.monotonicMs();
    dohSilences_[u] = 0;
    // The dashboard also tests plain upstreams that lookups may not use.
    if (transports_[u]->authenticated() || !match->probe || match->outageCheck) {
      detector_.onReply();
      if (!transports_[u]->authenticated()) plainMisses_ = 0;
    }
  }
  if (match->probe) {
    const uint32_t latency = static_cast<uint32_t>(clock_.monotonicMs() - match->sentMs);
    if (!ok) {
      finishProbe(*match, ProbeResult::kBadReply);
      return;
    }
    // It works: a stale Down/Degraded goes back to Unknown (standby), so it is usable
    // again and the dashboard folds it away with the other standbys. A test isn't
    // traffic: OK count, latency and an Up state are left alone. Plain upstreams keep
    // their state (only judged while plain fallback is in use).
    const HealthState before = health_[u].state();
    if (!match->healthProbe && transports_[u]->authenticated() && before != HealthState::kUp &&
        before != HealthState::kUnknown) {
      health_[u].reset();
      log_.log(LogLevel::kInfo, kTag, "%s: %s -> unknown (test passed)", transports_[u]->name(),
               healthStateName(before));
    }
    finishProbe(*match, ProbeResult::kOk, 0, latency, static_cast<uint8_t>(info.rcode));
    return;
  }
  if (!ok) {
    log_.log(LogLevel::kWarn, kTag, "%s: malformed reply, trying next upstream", transports_[u]->name());
    recordFailure(u);
    reroute(*match);
    trySend(*match);
    return;
  }
  recordSuccess(u, static_cast<uint32_t>(clock_.monotonicMs() - match->sentMs));
  const uint32_t token = match->token;
  const dns::Query q = match->q;
  match->used = false;
  sink_.onAnswer(token, q, msg, len, info, transports_[u]->authenticated());
}

void Forwarder::handleTooBig(int u, const uint8_t* msg, size_t len) {
  // The upstream answered (so it is alive), but the answer exceeds kMaxAnswer: no other
  // upstream will do better, so that one client gets SERVFAIL now instead of at the
  // deadline, and nobody is blamed (audit 2026-11).
  // Only authenticated transports can provide trustworthy evidence from a discarded
  // body whose full question is unavailable. UDP must match ID and question.
  if (!transports_[u]->authenticated()) return;
  lastReplyMs_[u] = lastActivityMs_[u] = clock_.monotonicMs();
  dohSilences_[u] = 0;
  detector_.onReply();
  const bool haveId = len >= 2;
  const uint16_t id = haveId ? static_cast<uint16_t>((msg[0] << 8) | msg[1]) : 0;
  for (Slot& s : slots_) {
    if (!s.used || s.needsSend || s.upstream != u) continue;
    if (haveId ? s.wireId != id : transports_[u]->pipelined()) continue;  // no ID: only one in flight
    // DEBUG: some names always do this (big TXT sets): one line per lookup at INFO
    // filled the log and each UART line blocks this task ~9 ms (seen on the board).
    log_.log(LogLevel::kDebug, kTag, "%s: answer for %s larger than %u bytes, answering SERVFAIL",
             transports_[u]->name(), s.q.qname, static_cast<unsigned>(kMaxAnswer));
    if (s.probe)
      finishProbe(s, s.healthProbe ? ProbeResult::kOk : ProbeResult::kBadReply);
    else
      finishFailed(s, Failure::kTooBig);
    return;
  }
}

void Forwarder::refreshTicket(uint64_t now) {
  const uint32_t margin = cfg_.ticketRefreshMarginMs;
  if (margin == 0 || probeActive_ || inFlight() > 0) return;  // never delay a client
  if (lastSubmitMs_ == 0 || now - lastSubmitMs_ > cfg_.ticketRefreshActiveMs) return;
  int u = -1;  // where the next query would go: the first available encrypted upstream
  for (size_t i = 0; i < count_; i++)
    if (transports_[i]->authenticated() && health_[i].available(now)) {
      u = static_cast<int>(i);
      break;
    }
  if (u < 0) return;
  ITransport* t = transports_[u];
  if (t->kind() == TransportKind::kUdp || t->connected()) return;
  const uint32_t lifetime = t->ticketLifetimeMs();
  const uint64_t issued = t->ticketIssuedMs();
  // No ticket yet (the first query's connect makes one), or one too short-lived to
  // keep ahead of: leave it to the normal path.
  if (lifetime < 2 * margin || issued == 0 || issued > now) return;
  if (now - issued + margin < lifetime) return;                             // more than `margin` left
  if (lastRefreshTryMs_[u] && now - lastRefreshTryMs_[u] < margin) return;  // failed recently
  if (cfg_.connectTimeoutMs > cfg_.maxBlockingMs) return;
  uint32_t open = 0;  // a free TLS slot only: a refresh never closes another connection
  for (size_t i = 0; i < count_; i++)
    if (transports_[i]->kind() != TransportKind::kUdp && transports_[i]->connected()) open++;
  if (open >= cfg_.maxTlsConnections) return;
  lastRefreshTryMs_[u] = now;
  t->forgetTicket();  // a resumed handshake would keep the old expiry
  if (t->connect(cfg_.connectTimeoutMs) != IoStatus::kOk) {
    t->close();  // says nothing about health: the next real query decides
    return;
  }
  detector_.onHandshake();
  ticketRefreshes_++;
  lastActivityMs_[u] = clock_.monotonicMs();  // idle-closes like any connection (idleCloseMs)
  log_.log(LogLevel::kDebug, kTag, "%s: TLS session renewed before its ticket expired", t->name());
}

void Forwarder::poll(uint32_t waitMs) {
  uint64_t now = clock_.monotonicMs();
  callStartMs_ = now;

  // 1. Close idle connections before the server does, so we never write into a
  //    half-closed socket.
  //    Plain UDP closes as soon as nothing is in flight: its next query gets a fresh
  //    socket on a new random source port, so an off-path spoofer can't learn the port
  //    once and then only guess 16-bit IDs (audit 2026-11).
  for (size_t i = 0; i < count_; i++) {
    ITransport* t = transports_[i];
    if (!t->connected() || busy(static_cast<int>(i))) continue;
    if (t->kind() == TransportKind::kUdp || now - lastActivityMs_[i] >= cfg_.idleCloseMs) t->close();
  }

  // 1b. Keep the preferred upstream's TLS resumption ticket fresh (ticketRefreshMs).
  refreshTicket(now);

  // 2. Send anything waiting (new, rerouted, or queued behind a busy DoH).
  driveProbe();
  sendPending();

  // 3. Receive. Only the first receive call may block, and each transport yields at
  //    most kMaxRepliesPerPoll messages, so a flood of forged replies cannot keep
  //    this task busy forever.
  uint32_t wait = waitMs;
  for (size_t i = 0; i < count_; i++) {
    const int u = static_cast<int>(i);
    for (size_t budget = kMaxRepliesPerPoll; budget > 0 && busy(u); budget--) {
      size_t len = 0;
      const IoStatus st = transports_[i]->receive(rxBuf_, sizeof(rxBuf_), len, wait);
      wait = 0;
      if (st == IoStatus::kOk) {
        handleReply(u, rxBuf_, len);
        continue;
      }
      if (st == IoStatus::kTooBig) {
        handleTooBig(u, rxBuf_, len);
        continue;
      }
      if (st == IoStatus::kClosed || st == IoStatus::kError) {
        log_.log(LogLevel::kInfo, kTag, "%s: connection %s with queries in flight", transports_[i]->name(),
                 st == IoStatus::kClosed ? "closed" : "failed");
        failTransport(u);
        sendPending();
      }
      break;
    }
  }

  // 4. Hedge slow queries to the next upstream, and fail those past the deadline.
  now = clock_.monotonicMs();
  for (Slot& s : slots_) {
    if (!s.used) continue;
    if (s.probe) {
      if (now >= s.deadlineMs) {
        closeAbandoned(s);
        finishProbe(s, ProbeResult::kTimeout);
      }
      continue;  // never hedged
    }
    if (now >= s.deadlineMs) {
      // Blame the upstream only if it had a fair chance (hedgeAfterMs since this send).
      // A query that reached it late, e.g. after a blackholed upstream used up the
      // budget in its connect timeout, says nothing about its health.
      if (!s.needsSend && s.upstream >= 0 && now - s.sentMs >= cfg_.hedgeAfterMs)
        blameSilence(s.upstream, s.sentMs, now);
      log_.log(LogLevel::kInfo, kTag, "no answer for %s in time", s.q.qname);
      closeAbandoned(s);
      finishFailed(s);
      continue;
    }
    if (!s.needsSend && now >= s.hedgeAtMs && s.attempts == 1) {
      Slot probe = s;
      probe.tried |= 1u << s.upstream;
      const int next = selectUpstream(probe, now, false);
      // Nowhere better: keep waiting.
      if (next < 0 || !mayConnect(s, next, now) || !roomToConnect(next, false)) continue;
      // Only blame an upstream that has gone silent. One that answered anything since
      // this query was sent is alive, just slow (e.g. a congested link right after the
      // internet comes back); marking it down would push every query onto the next one.
      blameSilence(s.upstream, s.sentMs, now);
      closeAbandoned(s);
      reroute(s);
      trySend(s);
    }
  }

  // 5. A newly confirmed need for a check gets the freed DoH connection before queued clients.
  if (!probeActive_) driveProbe();
  sendPending();
}

bool Forwarder::startProbe(const dns::Query& q) {
  if (probeActive_ || !q.hasQuestion) return false;
  for (size_t i = 0; i < count_; i++) probe_[i] = ProbeStatus{ProbeResult::kPending, 0, 0, 0};
  probeQ_ = q;
  probeNext_ = 0;
  probeActive_ = true;
  log_.log(LogLevel::kInfo, kTag, "testing %u upstreams", static_cast<unsigned>(count_));
  return true;
}

void Forwarder::sendPending() {
  Slot& probe = slots_[kMaxInFlight];
  if (probe.used && probe.needsSend && probe.healthProbe) trySend(probe);
  for (Slot& s : slots_)
    if (s.used && s.needsSend) trySend(s);
}

void Forwarder::driveProbe() {
  Slot& s = slots_[kMaxInFlight];
  if (s.used) return;  // share the existing reserved slot, one test at a time
  const uint64_t now = clock_.monotonicMs();
  int u = -1;
  dns::Query q;
  bool automatic = false, outageCheck = false;
  if (probeActive_) {
    if (probeNext_ >= count_) {
      probeActive_ = false;
      return;
    }
    u = static_cast<int>(probeNext_++);
    q = probeQ_;
  } else {
    for (size_t i = 0; i < count_; ++i) {
      if (transports_[i]->kind() != TransportKind::kDoH || !dohSilences_[i] ||
          dohSilences_[i] < cfg_.health.failuresToDown || health_[i].state() != HealthState::kDegraded)
        continue;
      u = static_cast<int>(i);
      break;
    }
    automatic = u >= 0;
    if (!automatic) u = outageCheckDue(now);
    if (u < 0 || !dns::makeSelfQuery(kHealthCheckName, dns::kTypeA, q)) return;
    outageCheck = !automatic;
  }
  s = Slot{};
  s.used = true;
  s.needsSend = true;
  s.probe = true;
  s.healthProbe = automatic;
  s.outageCheck = outageCheck;
  s.q = q;
  s.upstream = u;
  s.arrivalMs = now;
  s.deadlineMs = now + cfg_.probeTimeoutMs;
}

int Forwarder::outageCheckDue(uint64_t now) {
  // Twice as often if it's the turn of both kinds: a plain check costs the lookups nothing.
  if (now - lastCheckMs_ < (plainInUse() && !plainWorks() ? cfg_.outageCheckMs / 2 : cfg_.outageCheckMs) ||
      now - lastSubmitMs_ >= OutageDetector::kEvidenceMs)
    return -1;
  const bool outage = detector_.outage(now);
  if (!outage && !detector_.suspected(now)) return -1;
  // A connect that fails takes a second from all lookups: not while plain DNS works.
  const bool encrypted = !plainWorks() && (!outage || now - lastConnectFailMs_ >= cfg_.outageCheckMs);
  const bool plain = plainInUse() && !(encrypted && checkedPlain_);  // in turn
  if (!plain && !encrypted) return -1;
  for (size_t i = 0; i < count_; i++) {
    const size_t u = checkNext_[plain]++ % count_;
    if (transports_[u]->authenticated() == plain) continue;
    lastCheckMs_ = now;
    checkedPlain_ = plain;
    return static_cast<int>(u);
  }
  return -1;  // only plain ones, which every lookup tries
}

void Forwarder::finishProbe(Slot& s, ProbeResult r, int32_t tlsError, uint32_t latencyMs, uint8_t rcode) {
  const int u = s.upstream;
  s.used = false;
  // Probes are pinned to an upstream. Guard the index even if a slot loses that
  // assignment, so a failed probe cannot access memory outside the chain.
  if (u < 0 || static_cast<size_t>(u) >= count_) {
    probeActive_ = false;
    log_.log(LogLevel::kError, kTag, "test: invalid upstream index");
    return;
  }
  if (s.outageCheck) {  // handleReply() and trySend() have told the detector, but for silence
    if (!transports_[u]->authenticated()) {
      if (r == ProbeResult::kOk)
        health_[u].reset();  // it was blamed for names whose own server is dead
      else if (plainMisses_ < kPlainMisses)
        plainMisses_++;
    } else if (r == ProbeResult::kTimeout && !s.needsSend) {
      detector_.onCheckSilent(u, clock_.monotonicMs());
    }
    return;
  }
  if (s.healthProbe) {
    dohSilences_[u] = 0;
    // A check that never got onto the wire (e.g. all TLS slots occupied) is
    // not evidence of silence. A hard transport failure is conclusive.
    if (r == ProbeResult::kOk) {
      health_[u].onCheckSuccess();
    } else if (r != ProbeResult::kTimeout || !s.needsSend) {
      log_.log(LogLevel::kWarn, kTag, "%s: independent health check %s", transports_[u]->name(),
               probeResultName(r));
      recordFailure(u, true);
    }
    return;
  }
  probe_[u] = ProbeStatus{r, latencyMs, rcode, tlsError};
  if (probeNext_ >= count_) probeActive_ = false;  // that was the last one
  if (r == ProbeResult::kOk)
    log_.log(LogLevel::kInfo, kTag, "test %s: ok (%u ms, rcode %u)", transports_[u]->name(),
             static_cast<unsigned>(latencyMs), static_cast<unsigned>(rcode));
  else if (tlsError != 0)
    log_.log(LogLevel::kWarn, kTag, "test %s: %s (TLS error -0x%04x)", transports_[u]->name(),
             probeResultName(r), static_cast<unsigned>(-tlsError));
  else
    log_.log(LogLevel::kWarn, kTag, "test %s: %s", transports_[u]->name(), probeResultName(r));
}

}  // namespace upstream

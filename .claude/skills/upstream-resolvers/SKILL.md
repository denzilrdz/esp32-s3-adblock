---
name: upstream-resolvers
description: How encrypted upstream DNS works and how to change it. Use when touching DoT/DoH/plain-UDP transports, the fallback chain, the upstream health state machine, the response cache, TLS settings/certificate verification, or when adding a new upstream DNS provider.
---

# Upstream resolvers, fallback chain, cache

Design: [ARCHITECTURE.md §7](../../../docs/ARCHITECTURE.md).

## Code

| Piece                                                             | File                                                                           |
| ----------------------------------------------------------------- | ------------------------------------------------------------------------------ |
| Transport interface (strategy)                                    | `lib/core/upstream/transport.h`                                                |
| DoT framing, DoH HTTP/1.1 codec (Content-Length only, no chunked) | `lib/core/upstream/framing.{h,cpp}`                                            |
| Health state machine                                              | `lib/core/upstream/health.{h,cpp}`                                             |
| Forwarder: chain, in-flight table, hedging, deadlines             | `lib/core/upstream/forwarder.{h,cpp}`                                          |
| Response cache                                                    | `lib/core/cache/response_cache.{h,cpp}`                                        |
| Provider table + chain order from settings                        | `lib/core/config/config.cpp` (`buildChain`)                                    |
| ESP32 transports (DoT, DoH, UDP)                                  | `src/platform/transports.{h,cpp}` on `src/platform/tls_stream.{h,cpp}`         |
| Task (`dns_up`) and cache wiring                                  | `src/tasks/dns_service.{h,cpp}`                                                |
| Tests                                                             | `test/test_upstream`, `test/test_cache`, `test/test_stale`, `test/test_config` |

## Defaults

Built by `config::buildChain()` from the settings (primary = Cloudflare, secondary =
Quad9 by default):

| Order | Transport                         | IP:port                          | Verify name          |
| ----- | --------------------------------- | -------------------------------- | -------------------- |
| 1–2   | DoT (primary)                     | 1.1.1.1:853, 1.0.0.1:853         | `cloudflare-dns.com` |
| 3–4   | DoT (secondary)                   | 9.9.9.9:853, 149.112.112.112:853 | `dns.quad9.net`      |
| 5–6   | DoH (POST, HTTP/1.1), if `up_doh` | 1.1.1.1:443, 1.0.0.1:443         | `cloudflare-dns.com` |
| 7–8   | plain UDP, if `up_plain`          | 1.1.1.1:53, 9.9.9.9:53           | —                    |

Changing upstream settings on the dashboard restarts the device (transports are
created at boot in `startDnsService()`).

## Platform facts (Arduino 3.3.12 / IDF 5.5 / mbedTLS 3.6, verified in the SDK headers)

- **TLS:** `platform::TlsStream` drives mbedTLS directly on an lwIP socket:
  `mbedtls_ssl_set_hostname(<verify name>)` while connecting to the IP literal
  (we verify the name, never the IP), CA bundle via `platform::attachTrustedBundle`
  (never `esp_crt_bundle_attach`, CLAUDE.md), `mbedtls_ssl_conf_min_tls_version(TLS1_2)`, hardware RNG.
  TLS 1.3 is off in the prebuilt libs, so resumption uses TLS 1.2 tickets.
- **Session resumption:** `esp_tls` has no client-session API in this SDK, which is
  why `TlsStream` exists; it keeps the ticket with `mbedtls_ssl_get_session` /
  `mbedtls_ssl_set_session`.
- **Tickets expire from the full handshake:** Cloudflare's live 300 s (Quad9's
  7200 s) and a resumed handshake does not extend them (measured 2026-11-23 with
  chained resumptions). A board answering mostly from its cache reconnected only when
  an entry expired (google.com: TTL 300) and paid a full ~1.5 s handshake in the
  client's query. `Forwarder::refreshTicket()` therefore renews the preferred
  upstream with a full handshake (`forgetTicket()`, then connect) once less than
  `ticketRefreshMarginMs` (60 s) is left, only while nothing is in flight, a TLS slot
  is free and the LAN sent a query upstream in the last 30 min. `TlsStream` tells
  resumed from full handshakes by the session's `start` time (kept on resumption).
- **Memory:** each session takes a large piece of internal RAM (ARCHITECTURE.md §11), so the
  forwarder has at most 2 (`maxTlsConnections`); the daily blocklist download adds a third.
- **Trusted roots:** ESP-IDF's full bundle (150 roots), minus
  `util::kDistrustedRoots` removed at boot (`platform::installTrustedCaBundle`, log
  `[tls] CA bundle: 149 roots, 1 distrusted removed`).
- **Certificate dates:** mbedTLS doesn't check them (`MBEDTLS_HAVE_TIME_DATE` off),
  so DoT works before NTP sync. After sync, `TlsStream::peerDatesValid()` checks the
  server's own certificate, not the rest of the chain (`util::certValidity`, ±1 h); a bad date fails the connect with
  `-0x2700`. Never make a date check apply before the clock is synced.
- **Idle close:** Cloudflare and Quad9 close idle DoT connections after about 10 s.
  Reconnect lazily with resumption; don't send keep-warm queries (the ticket renewal
  above sends none: it only handshakes).
- **Quad9 DoH needs HTTP/2** (HTTP/1.1 gets 505), so it's not usable here.

## Health state machine

`Unknown → Up ⇄ Degraded → Down → Probing → Up/Down` (a failed connect is just a failure).

- 3 consecutive failures → Down.
- Probe backoff: 1 s, 2 s, 4 s … max 300 s, ±20 % jitter.
- The forwarder uses the first encrypted upstream that is not Down (or Down with its
  backoff elapsed: that query is the probe). `UpstreamStatus::retryDue` (also in `/api/stats`)
  tells such a leftover Down from one that is still waiting; it changes no decision.
- Plain UDP is chosen only when every encrypted upstream is Down. A query whose
  encrypted upstreams merely failed gets SERVFAIL, never a plain-text retry.
- Tests: `test/test_upstream/`, using `FakeTransport` + `FakeClock`. Assert every
  transition.
- **Upstream test** (`Forwarder::startProbe`, dashboard _Settings → DNS provider → Connections → Test all_, `POST
/api/upstreams/test`): one `example.com` A query per upstream in chain order, one at
  a time, in a reserved 33rd slot (never a client's). Ignores health and the
  plain-fallback rule, no hedge/reroute, `probeTimeoutMs` (5 s) each, stays within
  `maxTlsConnections`. A test isn't traffic: a pass only puts a Down/Degraded
  encrypted upstream back to Unknown (standby, usable again); an Up one stays Up, and
  OK counts/latency never change. A failure changes nothing, it is only shown
  (`probe` in `UpstreamStatus`, `test` per upstream in `/api/stats`). Plain upstreams
  keep their state. The dashboard folds every `unknown` upstream under "standby".

## Timing

- Total deadline 2.5 s per query from `submit()`; from its arrival no new connect after 4 s
  (`maxConnectAgeMs`) and nothing at all after 5 s (`maxAgeMs`). `dns_up` passes the time in its queue as
  `ageMs`. Between the two a query only goes over an open connection: one limit for both let a burst
  behind a dead first upstream fail although the second one was connected by then.
- Hedge to the next healthy upstream after 1.2 s. The hedge blames the first upstream
  only if there is no trustworthy sign of life since the query went out (slow is not down).
- At most `maxTlsConnections` (2) DoT/DoH connections at once: a new one closes the
  longest-idle one, or waits if all are busy (no hedge then).
  An uncapped cascade after an internet drop exhausted the internal RAM until a reboot.
- SERVFAIL at the deadline.
- Blocking budget: one `submit()`/`poll()` call starts a connect only if it fits in
  `maxBlockingMs` (4 s); `dns_up` feeds the watchdog after **each** call (a queue of
  them crash-looped the board with a dead primary).
- Connect: TCP stage capped at 1 s in `TlsStream`, TLS handshake gets the rest of the
  3 s. A full handshake measured ~1.5 s on the S3: don't lower the total below ~2.5 s.
- Blame at the deadline only if the upstream had `hedgeAfterMs` since the send; a
  failed transport reroutes every query assigned to it (incl. queued DoH ones).
- Silence (hedge or deadline) goes through `blameSilence()`: received valid late
  DoT/DoH replies count as evidence of life; plain UDP requires matching ID and question.
  Abandoned DoH exchanges are closed, so ordinary silence initially marks them Degraded.
  After `failuresToDown` consecutive silences without evidence of life, an independent
  encrypted `example.com` A check gets a 5 s reply window after sending. A failed check
  or silence while Probing marks DoH Down; genuine transport failures still count towards
  Down. Unsent queries can wait behind a check or try another encrypted upstream, but
  hedges must not abandon a pending response to wait behind a check. Other transports
  count at most one silence failure per upstream per `hedgeAfterMs`.
  A failure while already Down changes nothing; only a failed probe doubles backoff.
- An answer larger than `kMaxAnswer` (4 KB) is skipped by the transport, which
  reports `IoStatus::kTooBig` with its DNS ID (DoT deframer, DoH parser): that one
  query gets SERVFAIL at once, the upstream counts as alive and is not blamed, and
  a DoH connection stays open.
- Every encrypted upstream Down (plain fallback in use): their retries are capped at
  `outageProbeMs` as well, so plaintext DNS ends soon after one recovers.
- Outage (every upstream Down): retries capped at `outageProbeMs` (10 s); the first
  success resets the others to Unknown; plain upstreams are only judged during
  fallback and reset to Unknown when encrypted DNS returns. Test on hardware by
  unplugging the router's WAN cable for ~2 min.
- Test failover on hardware: Primary = custom with IP `192.0.2.1` (never answers),
  Secondary = quad9; certificate check: custom IP `1.1.1.1` with a wrong TLS name.
- At most `kMaxRepliesPerPoll` (64) replies are read per transport per `poll()`, so
  a flood of forged UDP replies can't monopolise the upstream task.
- In-flight table: 32 slots. Each upstream query gets a fresh random ID; a reply
  must match ID **and** question.

## Plain fallback

Used only when every encrypted upstream is Down. Log once per transition at WARN:
`ALL encrypted upstreams down - using PLAIN DNS via <name> (visible to ISP)`. The
dashboard warns on _Home_ and _Settings_. Clear AD on these answers. With the setting off
(`up_plain`, `ForwarderConfig::allowPlainFallback`) → SERVFAIL instead.

## Cache

- Key: lowercase wire qname + qtype + qclass + DO bit.
- Store with OPT stripped. Rewrite TTLs to `ttl - age` on serve.
- Negative TTL = min(SOA TTL, SOA MINIMUM), ≤ 3 h, or 30 s if there's no SOA.
- Never cache SERVFAIL/REFUSED/TC, TTL 0, answers to CD=1 queries or from plain DNS.
- An expired entry is a miss but stays for 24 h: `lookupStale()` gives it out only when no upstream answers
  (`upstream::OutageGate`, fed by `upstream::OutageDetector`), ARCHITECTURE.md §7.4. Expired entries are evicted first.
  Such a reply must go through the answer check, never has AD, and every lookup must still go upstream: never limit those to one at a time.
- Fixed pool and slab arena in PSRAM: **no malloc after boot**.
- An upstream change restarts the board (`config::requiresRestart()`), so the cache starts empty.

## Adding a provider

1. Confirm it supports DoT on 853 (or DoH over **HTTP/1.1** with POST
   `application/dns-message`). Test from the Mac:
   ```bash
   kdig -d @<ip> +tls-ca +tls-hostname=<name> example.com     # brew install knot
   curl -sv --http1.1 -H 'content-type: application/dns-message' \
     --data-binary @q.bin https://<ip>/dns-query -o /dev/null   # must be 200
   ```
2. Check its certificate chains to a root in the IDF bundle (`openssl s_client
-connect <ip>:853 -servername <name> -showcerts`).
3. Users can already use any DoT provider via the **custom** upstream setting
   (IP, second IP, TLS name, optional DoH). To make it a built-in choice: add a
   `Provider` value + `ProviderInfo` in `lib/core/config/config.{h,cpp}`
   (`providerName`, `parseProvider`, `info`), and an entry in the dashboard's
   provider choice (`src/web/page/settings.js`). Add its hosts to `PROTECTED` in
   `tools/build_blocklist.py`, so that no published list can block them.
4. Native tests in `test/test_config`: chain order and names for the new provider.
5. Document it in the README configuration table.

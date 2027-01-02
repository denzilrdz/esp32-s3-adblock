---
name: dns-protocol
description: Rules and checklist for DNS packet handling. Use before changing anything in lib/core/dns/ or the policy/reply code — query validation, EDNS0/OPT, truncation and TCP, blocked A/AAAA/HTTPS replies, local answers, Extended DNS Errors — or when debugging a malformed-reply report.
---

# DNS protocol rules

Code: `lib/core/dns/message.{h,cpp}` (parse/build), `name.{h,cpp}`,
`local_zones.{h,cpp}`, `rewrite_reply.{h,cpp}`, `answer_check.{h,cpp}`, `query_policy.h` (and `mdns_nsec.{h,cpp}`, only for the mDNS name); the pipeline that applies them is
`DnsService::processQuery()` in `src/tasks/dns_service.cpp`; the policy order is
`dns::decidePolicy()` and the whole decision order `dns::planQuery()`, both in
`query_policy.h` (adapter: `src/app/app_policy.h`). `GET /api/why` (`diag/why.*`) runs the
same `planQuery()`: a new layer needs a `WhyLayer` and a read-only source there. Only
names in the zone of "Is it working?" (`diag/dns_check.*`) are answered before all that. Tests:
`test/test_dns`, `test/test_local_zones`, `test/test_rules` (rewrites), `test/test_policy`, `test/test_answer`, `test/test_why`.
Design: [ARCHITECTURE.md §5](../../../docs/ARCHITECTURE.md).

## Incoming query validation (in order)

| Condition                                                                                                            | Action                                         |
| -------------------------------------------------------------------------------------------------------------------- | ---------------------------------------------- |
| len < 12, or QR = 1                                                                                                  | drop silently                                  |
| OPCODE ≠ 0                                                                                                           | NOTIMP                                         |
| QDCOUNT ≠ 1, or ANCOUNT/NSCOUNT ≠ 0                                                                                  | FORMERR                                        |
| bad name (label > 63, name > 255, compression in question, overruns packet, label byte not printable ASCII or a `.`) | FORMERR                                        |
| QCLASS ≠ IN                                                                                                          | REFUSED                                        |
| > 1 OPT, or malformed OPT                                                                                            | FORMERR                                        |
| OPT version > 0                                                                                                      | BADVERS (extended RCODE 16)                    |
| QTYPE = ANY (255)                                                                                                    | NOTIMP (in `processQuery`)                     |
| source IP not private/link-local/loopback                                                                            | drop (in `processQuery`; not an open resolver) |

## Replies we synthesize

- **Blocked A** → `0.0.0.0`; **blocked AAAA** → `::`, TTL = `blocked_ttl` (10 s).
- **Blocked HTTPS/SVCB/other types** → NOERROR, empty answer (NODATA), plus a
  synthetic SOA in the authority section with TTL and MINIMUM = `blocked_ttl`.
- **Never NXDOMAIN for blocked names.** RFC 8020 lets resolvers prune the whole
  subtree.
- Flags: QR = 1, RA = 1, AA = 0, AD = 0; copy ID, RD, CD; echo the question exactly,
  **letter case included** (`writeQuestionName()` from `Query::qnameCase`): resolvers
  using DNS 0x20 (Unbound `use-caps-for-id`) drop a reply whose question differs in
  case. Any new reply builder must use it; never `memcpy(q.qnameWire)` into a reply.
- If the query had OPT: add OPT (UDP size 1232, DO echoed) + EDE option 15 with
  info-code 15 "Blocked" (17 "Filtered" for a banned client). Old answers (ARCHITECTURE.md §7.4): 3, or 19 for
  NXDOMAIN, through `ClientReplyOptions::stale`.
- **Local:** `localhost`/`*.localhost` → 127.0.0.1 / ::1; RFC 6303 private reverse
  zones → NXDOMAIN; `use-application-dns.net` → NXDOMAIN; iCloud Private Relay
  canaries → NXDOMAIN only if enabled; `resolver.arpa` and below → NODATA for every
  type, no setting (RFC 9462 §6.1).
- **Private-use names** (`lan`, `internal`, `home.arpa` and below, with `priv_rev`) →
  NXDOMAIN, but only **after** the policy: a rewrite for `nas.lan` must win. New zones a
  user may want to rewrite go in `classifyPrivateName()`, not `classifyLocal()`.
  Exception: DS with DO for exactly `home.arpa` is forwarded (RFC 8375 §4).
- **Upstream timeout / all upstreams down** → SERVFAIL (never silence).
- **DNS rewrites** (`dns/rewrite_reply`, ARCHITECTURE.md §5.7): address rewrites
  answer A/AAAA, other types NODATA + SOA; aliases answer a CNAME chain plus the
  target's records (names decompressed, TTLs ≤ min(30 s, time left)), AD always 0,
  SERVFAIL for loops or target rcodes other than NOERROR/NXDOMAIN, TC when too big.
  A forwarded alias query carries the **client's** query in the pending slot: build
  every reply (answer, SERVFAIL) for that question, not the target's.

## Forwarded answers

- Strip the upstream OPT; rebuild our own for the client (EDNS is hop-by-hop).
- AD: pass through only if the upstream channel was authenticated (DoT/DoH) **and**
  the client set AD or DO. Clear it on plain-UDP fallback.
- Restore the client's ID; preserve the RD from the query; put back the client's
  spelling of the question (`finalizeForClient`, only over an uncompressed name of
  the same length).
- **Cache:** only answers from authenticated upstreams, never answers to CD=1 queries
  (unvalidated: RFC 6840 §5.9). The key is lowercase name, type, class, DO.
- **Answer check** (`dns::refuseAnswer()`, ARCHITECTURE.md §5.13): runs for every reply with an answer to a
  forwarded query, from the cache (old answers too) and in `onAnswer()`, for the client that gets it. Never cache
  its result, and give the cache the upstream's answer. A new path that serves an answer must call
  `policy_.refuses()`; rewrites and safe search don't. For `rebind` reply NODATA, never `0.0.0.0`.
- An answer over `Forwarder::kMaxAnswer` (4 KB) never arrives: the transport reports
  `IoStatus::kTooBig` and the client gets SERVFAIL at once.

## Size limits and TCP

- UDP limit = the client's OPT size clamped to [512, 1232], or 512 without OPT.
- Too big → header + question + OPT, TC = 1, ANCOUNT = NSCOUNT = 0 (and ARCOUNT = 1
  if OPT). Client retries over TCP/53.
- TCP/53: 2-byte big-endian length prefix, ≤ 2 connections (socket budget), listen
  backlog 1, 10 s idle timeout, a frame within 2 s, ≤ 4 in flight per connection and
  8 in all, each reply written within 1 s in total (`util::sendAllWithDeadline`; a
  per-`send()` timeout alone let a trickling reader trip the 5 s watchdog).
- UDP: once no more than 8 of the 32 pending slots are free, a client already
  holding 16 gets SERVFAIL (`clients::InFlightLimiter`); while the pool has room a
  busy client (a browser opening a page) may use more. `dns_io` yields a tick after
  16 datagrams in a row.

## Checklist for changing DNS code

1. Every read is bounds-checked against the packet length. No pointer arithmetic
   past `len`.
2. No allocation, `String` or logging above DEBUG on the hot path.
3. Add native tests in `test/test_dns/` for the happy path **and**:
   - truncated header, truncated question, label overrun;
   - compression loop / pointer in question;
   - QDCOUNT = 0 and 2;
   - OPT with bad length;
   - an oversized answer that triggers TC;
   - a mixed-case question (the reply must echo it exactly).
4. Check `ID`, flags, all four counts and the OPT in assertions, not just the
   answer RDATA.
5. Verify on hardware with `dig`:
   ```bash
   dig @<ip> doubleclick.net A        # 0.0.0.0, status NOERROR
   dig @<ip> doubleclick.net AAAA     # ::
   dig @<ip> doubleclick.net HTTPS    # NOERROR, ANSWER 0, AUTHORITY 1 (SOA), EDE 15
   # with rewrites nas.home -> 192.168.1.20 and yt.home -> restrict.youtube.com (from a LAN host:
   # the device's own lookups, 127.0.0.1, skip rewrites):
   dig @<ip> nas.home A               # 192.168.1.20, TTL <= 30, no ad flag
   dig @<ip> nas.home AAAA            # NOERROR, ANSWER 0, AUTHORITY 1 (SOA)
   dig @<ip> yt.home A                # CNAME restrict.youtube.com + its A records
   # with files.home -> nas.lan and no rewrite for nas.lan:
   dig @<ip> files.home A             # NXDOMAIN + CNAME nas.lan + SOA; "forwarded" in /api/stats unchanged
   dig @<ip> home.arpa DS +dnssec     # forwarded: NOERROR, ANSWER 0, signed NSEC/SOA in AUTHORITY
   dig @<ip> example.com +dnssec      # flags include ad
   dig @<ip> txt-big.example +bufsize=512   # tc set, then +tcp works
   # with a block rule for `akamaiedge.net` (`dig @1.1.1.1 www.microsoft.com` shows that it leads there):
   dig @<ip> www.microsoft.com A      # 0.0.0.0, EDE 15, no ad flag; the same from the cache
   # with "rebind" on, a public name with a home address:
   dig @<ip> 10.0.0.1.nip.io A        # NOERROR, ANSWER 0, SOA, EDE 15
   ```
6. A new way for a query to end goes through `DnsService::logged()` exactly once
   (ARCHITECTURE.md §4.4; `tools/test_web_pages.py` checks the shared pipeline).
7. Run the `security-checklist` skill: this code handles untrusted network input.

## RFCs

1035 (core), 2181 §9 (TC), 2308 (negative caching), 6303 (local zones),
6840 §5.7–5.8 (AD), 6891 (EDNS0), 7766 (TCP), 7830/8467 (padding), 8020 (NXDOMAIN
cut), 8375 (home.arpa), 8482 (ANY), 8767 (old answers), 8914 (EDE), 9460 (SVCB/HTTPS), 9462 (resolver.arpa).

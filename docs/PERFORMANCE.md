# DNS and memory profiling

## What changed

- The fixed cache's entry is 28 instead of 32 bytes. Its default allocation goes
  from 2,686,976 to 2,621,440 bytes (64 KiB saved), with the same 16,384 entries,
  2 MiB payload arena, millisecond-resolution 64-bit insertion time and TTL rules.
- A validated, lowercase question can be compared directly without walking the
  labels twice. The bounded mixed-case and compression checks remain as fallbacks;
  the question type, class, DNSSEC cache separation and case echo are unchanged.
- Case echo copies the wire name and only visits groups with uppercase case bits.
- The blocklist index, TLS allocation policy, TLS authentication, and network
  protocols are unchanged. There is no evidence yet for changing them.

## Repeatable host benchmark

From the repository root, using the same compiler and flags for both revisions:

```sh
c++ -O3 -DNDEBUG -std=c++17 -Ilib/core -Itest tools/bench_dns.cpp \
  lib/core/dns/{message,name}.cpp lib/core/cache/response_cache.cpp \
  lib/core/util/{civil_time,crc32}.cpp lib/core/blocklist/{format,index,matcher}.cpp \
  -pthread -o /tmp/adblock-bench
/tmp/adblock-bench
```

To measure the baseline, copy the same benchmark source into a checkout of the
base commit (`9202d1784af2c4648541d7b8719e43634bc46cb5`). The benchmark executes
five rounds of one million operations on 4,096 names in a warmed cache and a
synthetic 400,000-name blocklist (50% hits). Compare checksums and medians.

Example run, GCC 14.2.0 on AMD EPYC 9V74, pinned to one logical CPU. Timings
are nanoseconds per operation, not ESP32 response latency. The host is shared,
so individual samples vary substantially, especially for the blocklist.

| Operation | Baseline median | New median |
| --- | ---: | ---: |
| Parse | 98.7 | 112.7 |
| Response match | 54.9 | 15.5 |
| Reply finalisation | 144.7 | 38.6 |
| Blocklist | 364.3 | 373.0 |
| Cache hit | 171.5 | 118.8 |

Checksums matched. No meaningful improvement is claimed for parsing or blocklist
lookups. Host memory is not PSRAM; this test cannot predict ESP32 access latency.
The cache's byte savings are exact, not an extrapolation from benchmark timing.

## On-device profiling (development only)

Temporarily add `-DADBLOCK_PROFILE` to `build_src_flags` in the local
`[esp32_base]` section of `platformio.ini`, build and flash the appropriate board,
and open its normal 115200 baud serial monitor. Do not commit the flag or ship
this measurement build. Normal firmware has no profiling counters or probes.

The `[perf]` lines record:

- `dns.parse`, `dns.cache`, `dns.rewrite-cache`, `dns.blocklist` and `dns.query`:
  elapsed microseconds, sampled on the first call and every 1,024 calls per site.
  Cache timing includes lock wait. Blocklist includes custom rules and parent
  lookups. Query processing ends when a miss is queued, not when the upstream
  responds. Serial output can perturb overlapping samples; do not treat these
  diagnostic timings as production throughput or end-to-end DNS latency.
- `tls.connect`, `tls.setup`, and `tls.handshake`: internal 8-bit heap and PSRAM
  free bytes, largest free block, and boot-lifetime minimum, before and after each
  stage (including failures). These global snapshots include concurrent activity;
  they measure net heap changes and fragmentation, not individual allocations or
  transient TLS-only peak allocations. No domain names or addresses are logged.

Suggested hardware comparison, first with the base commit and then the candidate:

1. Use the same board, blocklist, settings, upstream and workload; record idle
   free RAM, PSRAM, largest block, and build identifier after boot and list load.
2. Test blocked, warm-cache, and previously unseen names in separate runs, then
   run `python3 tools/dns_load.py BOARD_IP 60000 70 24`. Compare throughput,
   errors, drops, answer latency from `/api/health`, and serial samples.
3. Repeat with the optional profiling build; capture TLS connection and handshake
   snapshots while forcing an upstream reconnect, failover, and recovery. Inspect
   largest block relative to free bytes (smaller ratio indicates fragmentation).
4. Exercise a list update and continue the load for at least 24 hours; compare
   minimum heap, PSRAM, largest blocks, restarts, DNS errors, and update failures.
5. Repeat on the USB-A hardware when its independent target is merged. Test the
   release build again with profiling disabled.

Native tests cover cache capacity/expiry including timestamp rollover, mixed-case
queries, compression, malformed/truncated questions, and maximum-length case echo.
Actual on-board timing and TLS/fragmentation measurements remain to be collected.

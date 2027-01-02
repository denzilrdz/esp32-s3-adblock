R"TEXT(
# HELP adblock_build_info Always 1; the firmware is in the labels.
# TYPE adblock_build_info gauge
adblock_build_info{version="1.0.0",build="a1b2c3d"} 1
# HELP adblock_healthy 1 if there is no issue (adblock_issue).
# TYPE adblock_healthy gauge
adblock_healthy 1
# HELP adblock_issue 1 for each issue there is now; the codes of /api/health.
# TYPE adblock_issue gauge
adblock_issue{code="blocking_off"} 0
adblock_issue{code="blocklist_empty"} 0
adblock_issue{code="blocklist_stale"} 0
adblock_issue{code="blocklist_update_failed"} 0
adblock_issue{code="plain_fallback"} 0
adblock_issue{code="upstream_down"} 0
adblock_issue{code="heap_low"} 0
adblock_issue{code="crashed"} 0
adblock_issue{code="clock_unsynced"} 0
adblock_issue{code="wifi_weak"} 0
adblock_issue{code="dns_slow"} 0
adblock_issue{code="socket_pressure"} 0
adblock_issue{code="queries_dropped"} 0
adblock_issue{code="fs_low"} 0
adblock_issue{code="temp_high"} 0
adblock_issue{code="task_stalled"} 0
adblock_issue{code="ota_rolled_back"} 0
adblock_issue{code="rules_off"} 0
adblock_issue{code="rules_incomplete"} 0
adblock_issue{code="storage_unreadable"} 0
adblock_issue{code="dns_down"} 0
adblock_issue{code="profiles_incomplete"} 0
adblock_issue{code="bans_incomplete"} 0
adblock_issue{code="rewrites_incomplete"} 0
adblock_issue{code="blocklist_on_flash"} 0
adblock_issue{code="follow_stale"} 0
# HELP adblock_uptime_seconds Time since the last start.
# TYPE adblock_uptime_seconds gauge
adblock_uptime_seconds 93784
# HELP adblock_boots_total Starts of the board, kept over restarts.
# TYPE adblock_boots_total counter
adblock_boots_total 12
# HELP adblock_crashes_total Starts after a crash, kept over restarts.
# TYPE adblock_crashes_total counter
adblock_crashes_total 1
# HELP adblock_blocking_enabled 0 while blocking is paused for everyone.
# TYPE adblock_blocking_enabled gauge
adblock_blocking_enabled 1
# HELP adblock_blocklist_names Names on the blocklist.
# TYPE adblock_blocklist_names gauge
adblock_blocklist_names 181442
# HELP adblock_blocklist_update_ok 1 if the latest update of the blocklist worked.
# TYPE adblock_blocklist_update_ok gauge
adblock_blocklist_update_ok 1
# HELP adblock_blocklist_updated_timestamp_seconds When the blocklist was last updated.
# TYPE adblock_blocklist_updated_timestamp_seconds gauge
adblock_blocklist_updated_timestamp_seconds 1798662000
# HELP adblock_dns_running 1 if the DNS service runs.
# TYPE adblock_dns_running gauge
adblock_dns_running 1
# HELP adblock_dns_encrypted 1 if lookups go out encrypted, 0 if plain DNS is in use or no encrypted server is usable.
# TYPE adblock_dns_encrypted gauge
adblock_dns_encrypted 1
# HELP adblock_dns_queries_total Lookups since the last start.
# TYPE adblock_dns_queries_total counter
adblock_dns_queries_total 61768
# HELP adblock_dns_tcp_queries_total Lookups over TCP, part of adblock_dns_queries_total.
# TYPE adblock_dns_tcp_queries_total counter
adblock_dns_tcp_queries_total 120
# HELP adblock_dns_blocked_total Lookups blocked by a list, a rule or a profile, or because the device is paused.
# TYPE adblock_dns_blocked_total counter
adblock_dns_blocked_total 15534
# HELP adblock_dns_profile_blocked_total Part of adblock_dns_blocked_total: by a profile.
# TYPE adblock_dns_profile_blocked_total counter
adblock_dns_profile_blocked_total 220
# HELP adblock_dns_cached_total Lookups answered from memory.
# TYPE adblock_dns_cached_total counter
adblock_dns_cached_total 26560
# HELP adblock_dns_stale_total Old answers, as no DNS server answered. Each is also in cached or forwarded.
# TYPE adblock_dns_stale_total counter
adblock_dns_stale_total 75
# HELP adblock_dns_forwarded_total Lookups sent to a DNS server.
# TYPE adblock_dns_forwarded_total counter
adblock_dns_forwarded_total 17913
# HELP adblock_dns_local_total Lookups the blocker answered itself.
# TYPE adblock_dns_local_total counter
adblock_dns_local_total 1500
# HELP adblock_dns_redirected_total Lookups that a redirect applied to.
# TYPE adblock_dns_redirected_total counter
adblock_dns_redirected_total 30
# HELP adblock_dns_failed_total Lookups without an answer (SERVFAIL).
# TYPE adblock_dns_failed_total counter
adblock_dns_failed_total 12
# HELP adblock_dns_refused_total Lookups of paused devices, or of one that asked too much.
# TYPE adblock_dns_refused_total counter
adblock_dns_refused_total 40
# HELP adblock_dns_invalid_total Lookups refused because they make no sense.
# TYPE adblock_dns_invalid_total counter
adblock_dns_invalid_total 4
# HELP adblock_dns_dropped_total Packets dropped without an answer.
# TYPE adblock_dns_dropped_total counter
adblock_dns_dropped_total 3
# HELP adblock_dns_send_failed_total Answers that could not be sent.
# TYPE adblock_dns_send_failed_total counter
adblock_dns_send_failed_total 1
# HELP adblock_dns_answer_seconds Average time to an answer over the last 5 minutes.
# TYPE adblock_dns_answer_seconds gauge
adblock_dns_answer_seconds 0.00825
# HELP adblock_dns_upstream_answer_seconds Average time a DNS server took over the last 5 minutes.
# TYPE adblock_dns_upstream_answer_seconds gauge
adblock_dns_upstream_answer_seconds 0.0284
# HELP adblock_cache_entries Answers in memory.
# TYPE adblock_cache_entries gauge
adblock_cache_entries 900
# HELP adblock_upstream_up 0 if this DNS server is down.
# TYPE adblock_upstream_up gauge
adblock_upstream_up{upstream="cloudflare-dot"} 1
adblock_upstream_up{upstream="quad9-dot"} 0
# HELP adblock_upstream_answers_total Answers of this DNS server since the last start.
# TYPE adblock_upstream_answers_total counter
adblock_upstream_answers_total{upstream="cloudflare-dot"} 17800
adblock_upstream_answers_total{upstream="quad9-dot"} 101
# HELP adblock_upstream_failures_total Failures of this DNS server since the last start.
# TYPE adblock_upstream_failures_total counter
adblock_upstream_failures_total{upstream="cloudflare-dot"} 5
adblock_upstream_failures_total{upstream="quad9-dot"} 7
# HELP adblock_heap_free_bytes Free internal memory.
# TYPE adblock_heap_free_bytes gauge
adblock_heap_free_bytes 140000
# HELP adblock_heap_min_free_bytes Least free internal memory since the last start.
# TYPE adblock_heap_min_free_bytes gauge
adblock_heap_min_free_bytes 113000
# HELP adblock_heap_largest_block_bytes Largest free piece of internal memory.
# TYPE adblock_heap_largest_block_bytes gauge
adblock_heap_largest_block_bytes 90112
# HELP adblock_psram_free_bytes Free external memory.
# TYPE adblock_psram_free_bytes gauge
adblock_psram_free_bytes 2000000
# HELP adblock_storage_used_ratio Used part of the storage, 0 to 1.
# TYPE adblock_storage_used_ratio gauge
adblock_storage_used_ratio 0.34
# HELP adblock_sockets_open Open network connections, 16 at most.
# TYPE adblock_sockets_open gauge
adblock_sockets_open 9
# HELP adblock_temperature_celsius Temperature of the chip.
# TYPE adblock_temperature_celsius gauge
adblock_temperature_celsius 47.3
# HELP adblock_wifi_signal_dbm Wi-Fi signal.
# TYPE adblock_wifi_signal_dbm gauge
adblock_wifi_signal_dbm -58
# HELP adblock_wifi_reconnects_total Wi-Fi reconnects since the last start.
# TYPE adblock_wifi_reconnects_total counter
adblock_wifi_reconnects_total 2
)TEXT"

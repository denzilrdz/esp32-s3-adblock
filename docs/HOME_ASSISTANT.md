# Home Assistant and Prometheus

The blocker can show its numbers in [Home Assistant](https://www.home-assistant.io/) or
[Prometheus](https://prometheus.io/): how much was blocked today, whether lookups go out encrypted, whether
something is wrong.

The numbers are totals for the whole home: no devices, no names of websites, no addresses. They need a **read-only
key**, which can't change anything. If you also want to [pause blocking from there](#4-pause-blocking), make a second key, the
**pause key**. Both are off until you make them.

## 1. Make a read-only key

In the dashboard, make a key under _Settings → Access and setup → Read-only key_ and copy it at once: it is shown only this one time. It
starts with `ab_`.

- The key opens two addresses, `/api/summary` and `/metrics`. Everything else still needs your password.
- There is one key. A new one replaces it, and programs with the old one stop getting numbers.
- It stays when you change the password or update the blocker. If you change the password because somebody knows it,
  replace the key too. Holding **BOOT** for 10 seconds removes it, and
  it isn't part of a backup.
- Like the dashboard, it travels unencrypted (`http`): use it only in your own network.

Try it on a computer in your network, with your key and the address of your blocker:

```bash
curl -H "Authorization: Bearer ab_..." http://192.168.1.2/api/summary
```

Use the IP address, as in the examples below (here `192.168.1.2`). Many programs, above all those in Docker, can't find
`s3adblock.local`. Give the blocker a fixed address in your router, or the programs lose it one day.

## 2. Home Assistant

Put the key into `secrets.yaml`, with the word `Bearer` before it:

<!-- file: secrets.yaml -->

```yaml
adblock_key: "Bearer ab_0123456789abcdef0123456789abcdef01234567"
```

Add this to `configuration.yaml` with your blocker's address, then restart Home Assistant:

<!-- file: configuration.yaml -->

```yaml
rest:
  - resource: http://192.168.1.2/api/summary
    headers:
      Authorization: !secret adblock_key
    scan_interval: 60
    sensor:
      - name: "Ad blocker: blocked today"
        unique_id: adblock_blocked_today
        icon: mdi:shield-check
        unit_of_measurement: lookups
        state_class: total_increasing
        availability: "{{ value_json.today is mapping }}"
        value_template: "{{ value_json.today.blocked }}"
      - name: "Ad blocker: lookups today"
        unique_id: adblock_queries_today
        icon: mdi:web
        unit_of_measurement: lookups
        state_class: total_increasing
        availability: "{{ value_json.today is mapping }}"
        value_template: "{{ value_json.today.queries }}"
      - name: "Ad blocker: share blocked today"
        unique_id: adblock_blocked_share
        icon: mdi:percent
        unit_of_measurement: "%"
        state_class: measurement
        availability: "{{ value_json.today is mapping }}"
        value_template: "{{ value_json.today.blockedPct }}"
      - name: "Ad blocker: answer time"
        unique_id: adblock_answer_time
        device_class: duration
        unit_of_measurement: ms
        state_class: measurement
        availability: "{{ value_json.answerMs is number }}"
        value_template: "{{ value_json.answerMs }}"
      - name: "Ad blocker: blocklist updated"
        unique_id: adblock_blocklist_updated
        device_class: timestamp
        availability: "{{ value_json.blocklist.updated is number }}"
        value_template: "{{ value_json.blocklist.updated | as_datetime }}"
      - name: "Ad blocker: issues"
        unique_id: adblock_issues
        icon: mdi:alert-circle-outline
        value_template: "{{ value_json.issues | join(', ') or 'none' }}"
    binary_sensor:
      - name: "Ad blocker: blocking"
        unique_id: adblock_blocking
        icon: mdi:shield
        value_template: "{{ value_json.blocking }}"
      - name: "Ad blocker: problem"
        unique_id: adblock_problem
        device_class: problem
        value_template: "{{ not value_json.ok }}"
      - name: "Ad blocker: encrypted"
        unique_id: adblock_encrypted
        icon: mdi:lock
        value_template: "{{ value_json.encrypted }}"
```

- **Today** starts at midnight, in the time zone set in the blocker. After a power cut up to an hour can be missing, and until the blocker knows the time, _today_ is not available.
- **Problem** is also on while blocking is paused, and after a crash until the next normal start. _Issues_ says what it
  is; the codes are explained in the [README](../README.md#health-check-for-monitoring).
- Once a minute is often enough. The blocker answers one page at a time, and the dashboard waits in the same line.

### What `/api/summary` answers

| Field                                                                | Meaning                                                                         |
| -------------------------------------------------------------------- | ------------------------------------------------------------------------------- |
| `ok`, `issues`                                                       | Whether all is well, and the codes of what isn't                                |
| `version`, `uptimeS`                                                 | Firmware, seconds since the last start                                          |
| `blocking`                                                           | `false` while blocking is paused for everyone                                   |
| `today.queries`, `today.blocked`, `today.blockedPct`                 | Since midnight; `today` is `null` until the time is known                       |
| `sinceStart.queries`, `.blocked`, `.cached`, `.forwarded`, `.failed` | Since the last start                                                            |
| `answerMs`                                                           | Average time to an answer over the last 5 minutes, `null` without lookups       |
| `encrypted`                                                          | Whether lookups go out encrypted                                                |
| `blocklist.names`, `blocklist.updated`, `blocklist.updateOk`         | Size, last update (Unix time, `null` if not known), whether the last try worked |
| `wifiDbm`, `tempC`                                                   | Wi-Fi signal and temperature of the chip                                        |

`today.blocked` leaves out paused devices, as on _Home_; the counters since the start include them.

## 3. Prometheus

Save the key alone, without `Bearer`, in a file that Prometheus can read, and add a job to `prometheus.yml`:

<!-- file: prometheus.yml -->

```yaml
scrape_configs:
  - job_name: adblock
    scrape_interval: 30s
    authorization:
      credentials_file: /etc/prometheus/adblock.key
    static_configs:
      - targets: ["192.168.1.2"]
```

30 seconds is a good interval; 15 is the shortest that makes sense. Two alarms to start with:

<!-- file: adblock.rules.yml -->

```yaml
groups:
  - name: adblock
    rules:
      - alert: AdBlockerDown
        expr: up{job="adblock"} == 0
        for: 5m
      - alert: AdBlockerIssue
        expr: adblock_issue == 1
        for: 30m
```

For a graph, for example in Grafana:

<!-- expr -->

```promql
sum(increase(adblock_dns_blocked_total[1h])) / sum(increase(adblock_dns_queries_total[1h]))
```

- Names that end in `_total` count up from 0 since the last start; `increase()` and `rate()` cope with that. Only
  `adblock_boots_total` and `adblock_crashes_total` go on over restarts.
- `adblock_dns_stale_total` goes up while no DNS server answers and the blocker uses [old answers](../README.md#when-no-dns-provider-answers).
  Each is also in `adblock_dns_cached_total`, or in `adblock_dns_forwarded_total` if the DNS servers were tried first.
- The counters of lookups overlap (a lookup that was sent to a DNS server can also fail), so they don't add up to
  `adblock_dns_queries_total`.
- `upstream="custom-dot"` is a DNS server of your own; its name and address are not shown.
- A value that isn't known, such as the answer time without any lookups, is left out.
- Each metric has a line that explains it: `curl -H "Authorization: Bearer ab_..." http://192.168.1.2/metrics`.

## 4. Pause blocking

Make the key under _Settings → Access and setup → Pause key_. It starts with `ap_` and is shown only once, like the other one.

- The key can do three things: pause blocking for 1 minute to 24 hours, turn it on again, and ask whether it is on. It opens
  only `/api/pause`. The read-only key doesn't open that, and the pause key doesn't show the numbers.
- **A pause always ends by itself.** A new one replaces the one before, also one from the dashboard.
- It is the same pause as on the dashboard: ads come back for every device. Bedtimes, limits of profiles, devices you
  paused and redirects stay as they are.
- Each pause made with the key, and each early end, is a line in the log on the serial port, with the address it came from. A
  pause that runs out isn't.
- Replacing, changing the password and **BOOT** work as for the read-only key. Whoever gets hold of the key can switch ad
  blocking off again and again until you remove or replace the key, but nothing else. **A pause that is running then still goes on:** end
  it on _Home_.

Put it into `secrets.yaml`, with the word `Bearer` before it:

<!-- file: secrets.yaml, pause -->

```yaml
adblock_pause_key: "Bearer ap_0123456789abcdef0123456789abcdef01234567"
```

### A switch

Add this to `configuration.yaml` with your blocker's address, then restart Home Assistant. Turning the switch off pauses
blocking for 30 minutes; after that it goes back on by itself.

<!-- file: configuration.yaml, switch -->

```yaml
switch:
  - platform: rest
    name: "Ad blocking"
    unique_id: adblock_switch
    icon: mdi:shield
    resource: http://192.168.1.2/api/pause
    scan_interval: 30
    headers:
      Authorization: !secret adblock_pause_key
      Content-Type: application/x-www-form-urlencoded
    body_on: "blocking=on"
    body_off: "blocking=off&minutes=30"
    is_on_template: "{{ value_json.blocking }}"
```

Home Assistant asks every 30 seconds, so a pause from the dashboard, or the end of one, shows up a little later. If you
already have a `switch:` in the file, add only the lines below it. The switch is missing if the key was wrong when Home Assistant
started: correct it and restart.

### A pause of any length

For automations, scripts and buttons, with the number of minutes you want:

<!-- file: configuration.yaml, commands -->

```yaml
rest_command:
  adblock_pause:
    url: http://192.168.1.2/api/pause
    method: post
    headers:
      Authorization: !secret adblock_pause_key
    content_type: application/x-www-form-urlencoded
    payload: "blocking=off&minutes={{ minutes | int }}"
  adblock_resume:
    url: http://192.168.1.2/api/pause
    method: post
    headers:
      Authorization: !secret adblock_pause_key
    content_type: application/x-www-form-urlencoded
    payload: "blocking=on"
```

In an automation or a script:

<!-- file: action -->

```yaml
- action: rest_command.adblock_pause
  data:
    minutes: 10
```

### With two blockers

**A pause counts only for the blocker that is asked.** It isn't copied to the other one, and your devices may use either, so ads
can stay blocked. To pause both, make a pause key on each, and add a second switch or command with the other address and key.

### For other programs

| Request                                               | Answer                                                                                                                                                  |
| ----------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `GET /api/pause`                                      | `{"blocking":false,"secondsLeft":1790}`. `secondsLeft` is 0 while blocking is on, and `null` for a pause from the dashboard that lasts until you end it |
| `POST /api/pause` with `blocking=off` and `minutes=5` | Pauses, 1 to 1440 minutes                                                                                                                               |
| `POST /api/pause` with `blocking=on`                  | Blocks again                                                                                                                                            |

```bash
curl -H "Authorization: Bearer ap_..." -d "blocking=off&minutes=5" http://192.168.1.2/api/pause
```

Always send the key in the header. In the address it isn't accepted.

## If it doesn't work

| Answer                    | What to do                                                                                                                                                          |
| ------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `401 login required`      | The key didn't arrive. The header is `Authorization: Bearer ab_...`                                                                                                 |
| `401 pause key required`  | The same for `/api/pause`. The dashboard password doesn't open it                                                                                                   |
| `400 send blocking=off…`  | The request isn't exactly one of those [above](#for-other-programs), or the `Content-Type` is missing                                                               |
| `401 wrong key`           | The key was replaced or removed, isn't complete, or is the other one of the two                                                                                     |
| `429 too many wrong keys` | After 5 wrong ones in a row an address has to wait, 30 seconds at first and up to 5 minutes. The right key works at once, and you can still log in to the dashboard |
| `403 unknown Host header` | Use the blocker's IP address or `s3adblock.local`, not a name of your own such as `blocker.lan`, and no proxy in between                                            |
| No answer                 | The address is wrong or has changed, or the program is in another network than the blocker                                                                          |

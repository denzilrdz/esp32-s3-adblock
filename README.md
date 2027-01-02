<div align="center">

# esp32-s3-adblock

**A Pi-hole on a tiny board.** It blocks ads and trackers for every phone, TV and laptop at home.

[![build](https://github.com/denzilrdz/esp32-s3-adblock/actions/workflows/build.yml/badge.svg)](https://github.com/denzilrdz/esp32-s3-adblock/actions/workflows/build.yml)
[![release](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fdenzilrdz.github.io%2Fesp32-s3-adblock%2Fupdate.json&query=%24.version&label=release&prefix=v&color=blue)](https://github.com/denzilrdz/esp32-s3-adblock/releases)
[![board: ESP32-S3 N16R8](https://img.shields.io/badge/board-ESP32--S3%20N16R8-e7352c)](#hardware)
[![OpenSSF Scorecard](https://api.scorecard.dev/projects/github.com/denzilrdz/esp32-s3-adblock/badge)](https://scorecard.dev/viewer/?uri=github.com/denzilrdz/esp32-s3-adblock)
[![OpenSSF Best Practices](https://www.bestpractices.dev/projects/17652/badge)](https://www.bestpractices.dev/projects/17652)
[![license: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

[**Install from the browser**](https://denzilrdz.github.io/esp32-s3-adblock/) ·
[**Try the demo**](https://denzilrdz.github.io/esp32-s3-adblock/demo/) ·
[Quick start](#quick-start) ·
[Router setup](docs/ROUTER_SETUP.md) ·
[How it works](#how-it-works) ·
[Architecture](docs/ARCHITECTURE.md) ·
[Design](docs/DESIGN.md) ·
[Write-up on DEV](https://dev.to/denzilrdz/i-built-a-pi-hole-on-an-esp32-s3-with-encrypted-dns-and-ota-rollback-4g3o) ·
[Project page](https://denzilrodrigues.dev/projects/esp32-s3-adblock?ref=gh-esp32-s3-adblock)

Built by [Denzil Rodrigues](https://denzilrodrigues.dev/?ref=gh-esp32-s3-adblock)

</div>

Plug a small ESP32-S3 board into a USB charger and tell your router to use it for DNS. Names of ads,
trackers and known malware sites then lead nowhere, on every device at home and with nothing to
install on them. It is for people who want what a Pi-hole does, without a computer that has to be
looked after.

**What it can't do:** remove ads from YouTube videos, or stop a device that uses its own encrypted DNS. If the
blocker is unplugged, websites stop loading until it is back. [All limits](#limitations)

<a href="https://denzilrdz.github.io/esp32-s3-adblock/demo/">
<img src="docs/img/hero.webp" alt="The dashboard on a tilted screen, with its charts standing out of the glass: the last 24 hours as columns, blocked today as a graph. In front of it a phone with the limits for the children's devices" width="100%" />
</a>

- **Limits for the children's devices.** Bedtimes, no TikTok or Roblox, safe search, or a pause right
  now. They hold in your Wi-Fi; mobile data or a VPN gets around them.
  [Family devices in the demo](https://denzilrdz.github.io/esp32-s3-adblock/demo/?see=family#devices)
- **Your provider can't read along.** Lookups leave your home encrypted. If that ever fails, plain DNS keeps
  the internet working, unless you switch that off. Who looked up what stays on the board until it
  restarts, or isn't kept at all if you prefer. [Privacy settings in the demo](https://denzilrdz.github.io/esp32-s3-adblock/demo/?see=privacy#settings)
- **No server to run.** No Raspberry Pi, no SD card, no operating system to update.
- **When a site breaks, you can fix it.** The dashboard shows what was blocked and why, and allows it
  for an hour or for good. If you like, the family gets a page to ask you.
  [What was blocked, in the demo](https://denzilrdz.github.io/esp32-s3-adblock/demo/#activity)
- **It keeps itself up to date.** A new blocklist arrives every night. New firmware is one click. The
  blocker checks that it comes from this project, and undoes a version that doesn't start properly.

<div align="center">
<img src="docs/img/board.webp" alt="The ESP32-S3 board in a red 3D-printed case, with its red power light glowing and an orange USB cable plugged in" width="480" />

The whole thing: one board, one USB cable. The 3D-printed case is optional.

</div>

## Contents

- **[No internet at home?](#no-internet-at-home)**
- [Quick start](#quick-start)
- [What it does](#features)
- [Limitations](#limitations)
- [How it compares](#how-it-compares)
- [Hardware and what was tested](#hardware)
- [How it works](#how-it-works)
- [Using it](#configuration): [redirects](#dns-rewrites) · [devices](#device-names-and-bans) ·
  [profiles](#profiles-for-some-devices) · [help page](#help-page) ·
  [names that lead somewhere else](#names-that-lead-somewhere-else) · [old answers](#when-no-dns-provider-answers) · [button and light](#button-and-light) ·
  [why is this blocked?](#why-is-this-blocked) · [stricter lists](#stricter-blocklists) · [backup](#backup-and-restore) · [a second blocker](#a-second-blocker)
- [For scripts and monitoring](#for-scripts-and-monitoring)
- [Privacy](#privacy)
- [Updating firmware](#updating-firmware)
- [Stop using the blocker](#stop-using-the-blocker)
- [Troubleshooting](#troubleshooting)
- [Development](#development) · [Roadmap](#roadmap) · [Support](#support) · [Credits](#credits)

## Quick start

You need:

- An **ESP32-S3 board marked N16R8**, such as the ESP32-S3-DevKitC-1. Check the metal cover
  of the chip before you buy: it must say **N16R8**. Boards marked N8R2 or N8R8, or
  without an "R", won't work.
- A USB cable that carries data (some only charge) and a computer with Chrome or Edge.
- A **2.4 GHz Wi-Fi** network and **admin access to your router**.

### 1. Install it on the board

1. Open the **[web installer](https://denzilrdz.github.io/esp32-s3-adblock/)** in Chrome
   or Edge on the computer.
2. Plug the board in. On the DevKitC-1, use the port marked **UART**.
3. Click the install button. A list opens: pick the entry that appears when you plug the
   board in (its name often contains _USB_, _UART_ or _CP210x_). Nothing there? See
   [Troubleshooting](#troubleshooting).
4. Click the _Install_ entry. When it asks about erasing, tick **Erase device** the first
   time, then confirm. The rest takes about a minute.

> [!IMPORTANT]
> **Already using the blocker?** Update it [from the dashboard](#updating-firmware)
> instead. The web installer always removes the password, the Wi-Fi details and all
> settings. With _Erase device_ ticked it also removes your rules, banned devices, device
> names and DNS rewrites. Without it they stay, and whoever then does the setup gets them.

<details>
<summary><b>Or build and flash from source</b> (macOS/Linux/Windows with PlatformIO)</summary>

```bash
git clone https://github.com/denzilrdz/esp32-s3-adblock && cd esp32-s3-adblock
cp src/secrets.example.h src/secrets.h      # optional Wi-Fi + OTA password, see comments
pio run -e esp32s3 -t upload                # flash firmware over USB
pio device monitor -e esp32s3               # watch it boot
```

Needs [PlatformIO](https://platformio.org/) (CLI or the VS Code extension) and Python
3.11+.

</details>

### 2. Connect it to Wi-Fi

1. On your phone, join the Wi-Fi network **`S3-AdBlock-XXXX`**. The blocker opens it when it
   starts for the first time.
2. A setup page opens ([this is how it looks](docs/img/setup-dark.png)). **No page after a few seconds?** Stay on this Wi-Fi, even if your
   phone says it has no internet, and open **`http://192.168.4.1`** in the browser.
3. Tap your home network and enter its password. Only 2.4 GHz networks work; for a hidden
   one, choose _Other network_, and if yours is missing, _Search again_.
4. **Choose a password for the blocker** (10 or more characters, not your Wi-Fi password). The
   blocker restarts and joins your Wi-Fi.

The setup network has no password and its pages aren't encrypted: somebody nearby with
special software can read both passwords as you send them, so
do the setup at home. If the blocker can't join your Wi-Fi, for example because of a typing mistake, the setup network
comes back after about a minute. Join it again: the page says what went wrong, as far as the blocker can tell.

Saved a password for a network that really has none? [Reset it with **BOOT**](#forgot-the-dashboard-password) and set it up
again.

### 3. Log in to the dashboard

Put your phone or computer back on your normal Wi-Fi, open `http://s3adblock.local` and
log in as `admin` with the password you chose. The page doesn't open? Look for `s3adblock`
in your router's list of connected devices and open its address instead, for example
`http://192.168.1.50`.

<details>
<summary><b>Built from source with Wi-Fi set in <code>src/secrets.h</code>?</b></summary>

Then there is no setup page. Unless `WEB_PASS` is a real password, the serial console
prints a **one-time setup code** (`pio device monitor`, or _Logs & Console_ in the web
installer; press _Reset Device_ if it stays empty). Log in as `admin` with the code, then choose a password of your own on the page that opens. Until a password is set, nothing can be changed, so nobody
else on your network can claim the blocker.

</details>

The dashboard always opens on a login screen and shows nothing before you log in. You
stay logged in while it is open (up to 24 h); _Log out_ is under _Settings → Access and setup_, and
changing the password logs out every browser.

While you're there, pick your **time zone** under _Settings → Technical details_
(default UTC; the page offers your browser's zone) so the daily list update runs at
night for you. Restoring a board? _Settings → Care → Restore_ brings
back everything from a backup file.

### 4. Point your network at it

1. **Write down on paper:** your router's current DNS setting, its address as a number (such as
   `http://192.168.1.1`; your phone's Wi-Fi settings show it as _Router_ or _Gateway_) and its
   password. You need them [if the internet stops](#no-internet-at-home), when you can't look
   anything up.
2. **Give the blocker a fixed address:** in the router's DHCP settings, reserve the address
   the blocker has now (the dashboard shows it under _Settings → Network → Address_). If you
   chose another one, unplug the blocker and plug it in again.
   Router can't do that? Use a [static IP](docs/ROUTER_SETUP.md#1-give-the-blocker-a-fixed-address).
3. **Check that address:** open `http://` followed by it, for example `http://192.168.1.50`.
   The blocker's login page must appear. Don't go on until it does.
4. **Set the router's DHCP DNS server** to that address and leave the second DNS field empty.
5. **Reconnect every device:** turn Wi-Fi off and on on phones, computers, TVs and consoles.
   On wired devices, unplug the network cable for a moment. Restarting the router usually
   does it for all of them. Devices keep their old DNS setting until they reconnect,
   sometimes for a day.

> [!WARNING]
> **IPv6 (most fibre and cable routers):** the router also advertises its own IPv6
> DNS, and devices will use it to skip the blocker. Turn off IPv6 DNS advertisement or
> IPv6 on the LAN. The blocker is designed for home networks, where IPv4 alone is
> sufficient. Some ISP routers lock the DNS fields; the guide lists workarounds. Full
> walkthrough and checks: **[docs/ROUTER_SETUP.md](docs/ROUTER_SETUP.md)**.

### 5. Check it works

On the dashboard, _Home → Check this device_ tests the browser you are using. For a phone,
open the dashboard there. Or open _Devices_ here, and on the phone a website you haven't
visited today: the phone's address (see its Wi-Fi settings) should appear within about a minute. If it doesn't, the phone
still uses another DNS: turn its Wi-Fi off and on, then go through
[the router guide](docs/ROUTER_SETUP.md#3-ipv6-the-most-common-bypass). (Did you set only
the router's _WAN_ or _Internet_ DNS? Then only the router appears there.) _Settings →
Access and setup → Finish setup_ walks you through the same steps and tests them.

After a while, _Home_ should show blocked lookups.

<details>
<summary><b>Or check from a terminal</b></summary>

Replace `192.168.1.50` with the blocker's address:

```console
$ dig @192.168.1.50 doubleclick.net +short
0.0.0.0
$ dig @192.168.1.50 example.com +short
<one or more real IP addresses>
```

The first name is blocked; the second gets a real answer, fetched over DNS-over-TLS.

</details>

<a id="features"></a>

## What it does

**Blocking**

- **One list for the whole home.** The default list has about 180,000 names and rarely gets in the way. Two
  [stricter ones](#stricter-blocklists) have about 261,000 and 398,000, and
  [your own](#your-own-blocklist) can have up to 900,000. A listed domain also blocks its subdomains.
- **Trackers behind another name.** Some sites hide a tracker behind a name of their own. The blocker looks
  [where a name leads](#names-that-lead-somewhere-else) and blocks it too.
- **Your own allowed and blocked sites,** for an hour or for good, also as a [pattern](#patterns) like
  `ads*.example.com`.
- **A new list every night** at 02:00 local time (you can change that). An unchanged list isn't
  downloaded again, and a bad download never replaces the working one.
- **Pause** blocking for everyone, from the dashboard or, if you like, with the [button on the
  board](#button-and-light).

**Your family's devices**

- **[Profiles](#profiles-for-some-devices)** for the devices you choose: bedtimes, blocked services (YouTube,
  TikTok, Roblox and 20 more), safe search, rules of their own, or a pause.
- **[Help page](#help-page)**, off by default: when a site doesn't work, anybody at home can pause ad
  blocking for their own device for 5 minutes, or ask you to unblock the site.
- **[Names](#device-names-and-bans)** for devices, and a pause for a single one. Many devices are
  [recognized](#names-the-blocker-finds) without you doing anything.

**Lookups**

- **Encrypted.** DNS-over-TLS to Cloudflare (1.1.1.1) and Quad9 (9.9.9.9) by fixed IP, with certificates
  checked and TLS sessions resumed. DNS-over-HTTPS if that is blocked. Plain DNS only as a last resort,
  and you can switch that off.
- **Fast.** Blocklist and answer cache are in RAM: names asked for before are answered in milliseconds.
- **[Redirects](#dns-rewrites)** (DNS rewrites): give a name, or every subdomain with `*.example.com`, an IPv4 or
  IPv6 address or another domain (CNAME), for good or for a time. Handy for reaching a
  device at home by name, or for testing a server before its DNS changes.
- **For privacy:** query padding, DNSSEC "validated" flag pass-through, local answers for private names, and
  Firefox's DoH canary so Firefox keeps using the blocker.

**Looking after it**

- **[Dashboard](#configuration)** at `http://s3adblock.local`, for phone and computer, with a test whether
  the device in your hand uses the blocker.
- **It stays up.** Several DNS servers with their health tracked, an answer within a few seconds or a clean
  SERVFAIL, [old answers](#when-no-dns-provider-answers) during an internet outage, a watchdog on every task, Wi-Fi supervision, and automatic rollback of bad firmware. The
  dashboard tests every DNS server with one click.
- **[Backup](#backup-and-restore)**: settings, rules, lasting redirects, devices and profiles in one file, for the same
  or a new board.
- **[A second blocker](#a-second-blocker)** can copy the first one, so that the internet goes on when one is
  unplugged.
- **[Home Assistant and Prometheus](docs/HOME_ASSISTANT.md)** can show its numbers, with a key that only reads
  totals, and pause blocking with a second key.
- **[A light](#button-and-light)** on the board can show whether all is well.
- **[Scheduled reboot](#scheduled-reboot)**, if you want one: every day or once a week.
- **Secure by default:** password chosen during the Wi-Fi setup and stored as a hash, login lockout, CSRF
  and DNS-rebinding checks, list downloads over HTTPS only, [signed updates](#updating-firmware), DNS answers for your own network only.
  If you switch it on, websites can't use a public name to [reach devices in your
  home](#names-that-lead-somewhere-else).

## Limitations

- **Your home needs the blocker to be on.** Devices look up every site through it. If it is
  unplugged or broken, websites stop loading until it is back or you set your router's DNS
  back to automatic. [A second blocker](#a-second-blocker) helps. See [No internet at home?](#no-internet-at-home)
- **Bedtimes and blocked services** hold in your Wi-Fi only, and there are ways around them:
  [what profiles can't do](#profiles-for-some-devices).
- **A tracker on the site's own server isn't caught.** If a site runs it there, or passes the data on from there, it
  looks like the site itself. DNS can't see it.
- **It isn't a virus scanner.** It stops lookups of names on its list, nothing else.
- **YouTube and similar ads** come from the same domains as the videos: DNS can't
  block them without breaking the site.
- **IPv6 DNS from the router** and **browser/OS secure DNS** (Firefox DoH set by hand,
  Chrome custom secure DNS, Android Private DNS, iCloud Private Relay) bypass any DNS
  blocker. See [docs/ROUTER_SETUP.md](docs/ROUTER_SETUP.md).
- **Devices with hard-coded DNS** (some TVs) need a router firewall rule.
- **The dashboard is plain HTTP** (login form + session cookie): fine on a home LAN
  you trust, not on a shared network.
- **No DHCP server** (yet): your router must hand out the device as DNS.
- DNS is served over IPv4 only.

## How it compares

From the projects' own pages and code, read on 31 December 2026:

|                                       | **esp32-s3-adblock**                                                               | [Pi-hole](https://docs.pi-hole.net/)                                                                                             | [AdGuard Home](https://github.com/AdguardTeam/AdGuardHome)                                                                                                                                                | [esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock), the original |
| ------------------------------------- | ---------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------- | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------------------- |
| Runs on                               | an ESP32-S3 board (N16R8)                                                          | [a computer with Linux](https://docs.pi-hole.net/main/prerequisites/), such as a Raspberry Pi: 512 MB of RAM, 2 GB of disk       | a computer with Linux, macOS, FreeBSD or [Windows](https://adguard-dns.io/kb/adguard-home/getting-started/), such as a [Raspberry Pi](https://adguard-dns.io/kb/adguard-home/raspberry-pi/), or in Docker | an ESP32-C3 board, without PSRAM                                                |
| To keep up to date                    | the firmware, one click                                                            | the operating system and Pi-hole                                                                                                 | the operating system, and AdGuard Home: [one click, except in Docker, Home Assistant and Snap](https://adguard-dns.io/kb/adguard-home/getting-started/#update)                                            | the firmware, by upload                                                         |
| Encrypted lookups                     | built in (DNS-over-TLS, DNS-over-HTTPS)                                            | with a second program, such as [dnscrypt-proxy](https://docs.pi-hole.net/guides/dns/dnscrypt-proxy/)                             | [built in](https://github.com/AdguardTeam/AdGuardHome#comparison-pi-hole) (DNS-over-TLS, DNS-over-HTTPS, DNSCrypt)                                                                                        | no                                                                              |
| Size of the blocklist                 | up to 900,000 names                                                                | no limit named                                                                                                                   | no limit named                                                                                                                                                                                            | about 250,000; 537,000 without firmware updates over Wi-Fi                      |
| Rules by device                       | profiles, with bedtimes and services to block                                      | [groups](https://docs.pi-hole.net/group_management/) with their own lists and rules; times aren't mentioned                      | [settings for each device](https://adguard-dns.io/kb/adguard-home/configuration/): services to block, safe search, parental protection; a schedule for blocked services is in the general settings        | ban a device                                                                    |
| Names for things at home              | redirects, for good or for a time                                                  | [yes, for good](https://docs.pi-hole.net/ftldns/configfile/)                                                                     | [yes, for good](https://adguard-dns.io/kb/adguard-home/configuration/)                                                                                                                                    | not named                                                                       |
| History                               | names until a restart, totals for 30 days                                          | names, [91 days](https://docs.pi-hole.net/ftldns/configfile/) unless you change it                                               | names, from [an hour to a year](https://adguard-dns.io/kb/adguard-home/configuration/)                                                                                                                    | counts per device                                                               |
| Trackers behind another name          | blocked                                                                            | [blocked](https://docs.pi-hole.net/ftldns/configfile/#cnamedeepinspect)                                                          | [blocked](https://adguard-dns.io/kb/adguard-home/faq/)                                                                                                                                                    | not named                                                                       |
| Public names that point into the home | refused, if you switch it on                                                       | no setting of its own; [an extra line](https://docs.pi-hole.net/ftldns/configfile/#dnsmasq_lines) for dnsmasq can do it          | refused, if you switch on [one of its filters](https://github.com/AdguardTeam/AdGuardHome/issues/102)                                                                                                     | not named                                                                       |
| A second one with the same rules      | built in                                                                           | with [another project](https://github.com/lovelaze/nebula-sync)                                                                  | with [another project](https://github.com/bakito/adguardhome-sync); built in is [asked for](https://github.com/AdguardTeam/AdGuardHome/issues/8151)                                                       | not named                                                                       |
| Home Assistant                        | shows the numbers and can pause blocking, [set up by hand](docs/HOME_ASSISTANT.md) | [an integration](https://www.home-assistant.io/integrations/pi_hole/), which can also pause blocking                             | [an integration](https://www.home-assistant.io/integrations/adguard/), which can also switch protection off                                                                                               | not named                                                                       |
| Prometheus                            | built in                                                                           | with [another project](https://docs.pi-hole.net/main/projects/); built in is [in work](https://github.com/pi-hole/FTL/pull/2943) | not built in: [asked for](https://github.com/AdguardTeam/AdGuardHome/issues/516)                                                                                                                          | not named                                                                       |
| Answer cache                          | yes                                                                                | yes                                                                                                                              | [yes](https://adguard-dns.io/kb/adguard-home/configuration/)                                                                                                                                              | planned                                                                         |
| DHCP server                           | no                                                                                 | [yes](https://github.com/pi-hole/pi-hole)                                                                                        | [yes](https://github.com/AdguardTeam/AdGuardHome#comparison-pi-hole)                                                                                                                                      | an idea for later                                                               |
| Devices can ask it over IPv6          | no                                                                                 | [yes](https://github.com/pi-hole/pi-hole)                                                                                        | [yes](https://adguard-dns.io/kb/adguard-home/configuration/)                                                                                                                                              | no                                                                              |

Pi-hole and AdGuard Home can do more and remember more: good choices if a server runs at home anyway. This project
is for homes without one. For Pi-hole, encrypted lookups without a second program are [in its development
version](https://github.com/pi-hole/FTL/pull/2940), not yet in v6.9.1.

<a id="hardware"></a>

## Hardware and requirements

| Board                                      | Status      | Notes                                                   |
| ------------------------------------------ | ----------- | ------------------------------------------------------- |
| **ESP32-S3-DevKitC-1, WROOM-1-N16R8**      | Supported   | 16 MB flash, 8 MB octal PSRAM.                          |
| Other ESP32-S3 boards with an N16R8 module | Should work | Needs 16 MB flash and 8 MB **octal** PSRAM (`qio_opi`). |

Only the ESP32-S3 is supported: the blocklist and DNS cache live in PSRAM, and the
partition table needs 16 MB of flash.

**Power:** any stable 5 V USB supply: a phone charger, a computer, or a router's USB
port if it has one. Cheap or loose cables can brown out the board during Wi-Fi transmission; if it reboots
randomly, try another cable or charger. Keep the PCB antenna away from metal.

Everything else you need is in the [quick start](#quick-start).

**What was tested** for 1.0, on a real ESP32-S3-DevKitC-1 (N16R8). The outage and the damaged storage were
simulated with test versions of the firmware, and mostly a computer pressed **BOOT** over USB:

- An internet outage of 60 seconds: no lookup waited longer than about 4 seconds for its answer.
- Profiles: a bedtime that starts and ends on time, and a pause.
- The help page, with its requests answered on the dashboard.
- Bursts of up to 16 lookups at the same moment: none of 5,250 lookups in 450 bursts was lost.
- Setup, and a password reset with **BOOT**, also by hand with a phone.
- An open network with the name of the home Wi-Fi, from a phone next to the board: in three restarts and a setup the blocker
  never joined it, and the setup page didn't offer it.
- Updates over Wi-Fi, wrong and slow uploads, and damaged storage.
- Signed updates, with keys made for the test: 0.10.0 took the signed file, and nine changed or wrongly signed files were refused.
- Disguised trackers, and names that point into the home.
- Pausing with **BOOT**, and the light, also by hand: steady while it works, slow yellow blinking while paused, quick red
  blinking during the setup.
- The read-only key: it opens its two pages only, and still works after a restart.
- Steady use with the firmware of 1.0: test lookups next to the normal use at home, and every one got an answer. No
  restart, no lost Wi-Fi, and never less than 80 KB of internal memory free.
- The update from 0.10.0 to a late test version of 1.0, back to 0.10.0 and to 1.0 again: password, settings, rules, bans and
  the blocklist stayed.

Earlier versions were also tested there with hidden networks and a wrong Wi-Fi password, failover to Quad9, plain DNS
as a last resort on and off, the daily list update, and the automatic rollback of a bad update.

**A second blocker** was tested with one real board and one simulated board, a program on a computer that uses the same code.
Each was the main blocker once, also with 2,000 long rules to copy. Two real boards have not run side by side, let alone for
weeks. With two access points of one name the blocker joined one or the other; whether it always takes the stronger one
hasn't been checked.

No other board and not every router was tested: please
[report what doesn't work](https://github.com/denzilrdz/esp32-s3-adblock/issues).

## How it works

For the story behind the design (the PSRAM blocklist index, DNS-over-TLS on a
microcontroller and OTA updates that roll back), read
[Pi-hole without the Pi](https://dev.to/denzilrdz/i-built-a-pi-hole-on-an-esp32-s3-with-encrypted-dns-and-ota-rollback-4g3o) on DEV.

```mermaid
flowchart LR
    C([Client query]) --> IO[dns_io task]
    IO -->|local name| L[Answer on the device]
    IO -->|rewritten| RW["Your IP, or a CNAME<br/>to another domain"]
    IO -->|blocked| B["0.0.0.0 / :: / NODATA"]
    IO -->|cached| K[Answer from PSRAM cache]
    IO -->|otherwise| U[upstream task]
    U --> DOT["DNS-over-TLS<br/>Cloudflare, Quad9"]
    DOT -.->|port 853 blocked| DOH[DNS-over-HTTPS]
    DOH -.->|all encrypted upstreams down| P[plain DNS]
```

**Blocking.** Domains are stored as 48-bit hashes in a bucketed index (65,536 buckets).
For `a.b.ads.example.com` the device checks the name and each parent down to
`example.com`, so one list entry blocks a whole subtree. Your allowlist
wins over your custom blocklist and over the main list; redirects and a device's profile come before all three. Blocked `A` queries get
`0.0.0.0`, `AAAA` gets `::`, and anything else (including the `HTTPS` records modern
browsers ask for) gets an empty answer, never NXDOMAIN. An answer from the DNS provider or the cache is looked at
as well: if a CNAME in it leads to a blocked name, the name you asked for is blocked.

**Rewrites.** A rewrite answers a name with your own address before the blocklist is
consulted, also while blocking is paused; banned devices stay blocked. An IP
rewrite answers `A` or `AAAA` and leaves the other types empty, so a real IPv6 or
`HTTPS` answer can't slip past it. A domain rewrite answers with a CNAME and resolves
that domain for the client. Devices keep such answers for at most 30 seconds.

**Encrypted DNS.** Allowed queries go to Cloudflare or Quad9 over DNS-over-TLS (port
853), connecting by IP and verifying the provider's certificate name, so no plaintext
lookup is needed to find the resolver. Your ISP sees only an encrypted connection
to 1.1.1.1 or 9.9.9.9; you trust Cloudflare or Quad9 with the names instead (pick the order on the dashboard). If port 853
is blocked, the device uses DNS-over-HTTPS (port 443). Only when every encrypted upstream is down does
it fall back to plain DNS, and it says so in the log and on the dashboard.
A full recursive resolver like Unbound would be slow on this CPU and [show the ISP
_more_](docs/ARCHITECTURE.md#13-is-an-unbound-style-recursive-resolver-feasible-here).

**Cache.** Answers are cached in PSRAM with their real TTLs, so repeat lookups are
answered locally in milliseconds. Expired ones stay for a day, only for the case that
[no DNS provider answers](#when-no-dns-provider-answers).

**Daily update.** At 02:00 local time (plus a few random minutes), once the clock is
synced over NTP, the device fetches the list over verified HTTPS. A list is only installed
after its header, size, checksum and ordering check out; otherwise the current one
stays and it retries hourly. The default list (StevenBlack + Hagezi Light; social and messaging apps keep working) is
rebuilt daily by this repository's CI and published at
`https://denzilrdz.github.io/esp32-s3-adblock/blocklist.bin`, with
[two stricter ones](#stricter-blocklists) next to it. If no source
changed, boards skip the download. (The former address, a release asset, stopped updating on
2026-12-07; boards on that default move to the new one when they update their firmware.)

Design details, memory budget and threading: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

<a id="configuration"></a>

## Using it

Everything is on the dashboard at `http://s3adblock.local` (stored in flash/NVS,
survives updates):

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/dashboard-dark.png" />
  <img src="docs/img/dashboard-light.png" alt="Home page of the dashboard: how many lookups were blocked today compared with yesterday, the last 24 hours as bars, where answers came from, and how long they took" width="100%" />
</picture>

- **Home:** how much was blocked today and this week, compared with yesterday, how lookups
  were answered and how long that took, and which devices ask most.
- **Activity:** every lookup, with the reason why it was blocked or answered.
- **Devices:** what each device asks for; name one, pause one; requests of the [help page](#help-page).
- **Blocking:** the blocklist, your own allowed and blocked sites, and redirects.
- **Settings:** everything else, including the colours (six accents, dark or light, kept in
  each browser).

<img src="docs/img/phone-dark.png" alt="The Home page on a phone: blocked today, a button for a site that isn't working, and a menu at the bottom" width="260" />

<img src="docs/img/colours.png" alt="The Home page on a phone in each of the six accents: blue, green, pink, violet, orange and grey" width="100%" />

The page needs Safari 16.4, Chrome 111, Firefox 113 or newer.

| Setting                                                                         | Default                                                    |
| ------------------------------------------------------------------------------- | ---------------------------------------------------------- |
| Primary / secondary upstream                                                    | Cloudflare / Quad9 (or a custom DoT server: IP + TLS name) |
| DoH fallback / plain-DNS fallback                                               | on / on                                                    |
| Old answers when no provider answers                                            | on                                                         |
| Query padding, DNSSEC AD pass-through                                           | on                                                         |
| Blocked answer TTL                                                              | 10 s                                                       |
| Firefox DoH canary / iCloud Private Relay opt-out                               | on / off                                                   |
| Private names (`.lan`, `.internal`, `home.arpa`) and reverse lookups stay local | on (turn it off if your own DNS server knows them)         |
| Blocklist URL and daily update time                                             | this repo's daily list, 02:00                              |
| Time zone                                                                       | UTC (50 zones in a dropdown, or any POSIX TZ string)       |
| Scheduled reboot                                                                | never (or every day / every week at a set time)            |
| CPU speed                                                                       | 240 MHz (or 160 MHz)                                       |
| Query log: full, without client addresses, or off                               | full (memory only, gone after a restart)                   |
| Custom block / allow rules, banned clients, pause                               |                                                            |
| Allow rules for 1 hour, or 1 min to 24 h by script (up to 32)                   | none                                                       |
| DNS rewrites (up to 64, for good or 15 min to 24 h)                             | none                                                       |

A device keeps a blocked answer for the _Blocked answer TTL_: a site that you allow, or a pause, works on it only after
that time. Many browsers keep an answer for up to a minute anyway.

`src/secrets.h` only holds first-boot defaults (Wi-Fi, initial dashboard password, the
network OTA password). It is gitignored.

### Device hostname

Set _Settings → Network → Name_ to give each blocker a unique name (for
example, `adblock-01`). Use 1–31 ASCII letters, digits or hyphens, starting and ending
with a letter or digit, without `.local`; it is stored in lowercase.
Saving a new one restarts the board, which is then at the new `.local` address.
The name is used for DHCP, mDNS and ArduinoOTA. It is not restored from backups, so that two boards don't end up with the same one.

### Backup and restore

_Settings → Care → Backup_ downloads one JSON file
(`s3adblock-settings-<date>-<time>.json`) with everything in the table above except
rewrites and allow rules that end by themselves, plus your block/allow rules, banned clients,
device names and profiles. **Passwords and Wi-Fi are never in it**, so it is safe to keep with your notes. _Restore_ takes that
file back, on the same board after an erase or on a second board:

- The whole file is checked first; one bad value (named in the error, e.g.
  `rules.block: invalid domain "ads..com"`) and nothing changes.
- Each section in the file replaces that part of the device (rules, bans, device names, rewrites and profiles as whole
  lists); a section you delete from the file leaves that part as it is. You can edit
  the file by hand.
- **Only restore files you trust.** A file can bring its own DNS server, whose owner sees every lookup and can
  change the answers, redirects that send a site to a wrong address, and another blocklist
  address, which is loaded at once and replaces a list you uploaded. The dashboard names all of them and asks
  first; a script gets no question.
- If the power goes during a restore, a part may be restored and a part not. Restore the same file again.
- Changing the upstream DNS or the CPU speed restarts the device; everything else applies at once.
- Scripts: `curl -u admin:<password> http://s3adblock.local/api/settings/export -o settings.json`
  and `curl -u admin:<password> -H 'X-Requested-With: adblock' -F f=@settings.json http://s3adblock.local/api/settings/import`.

### A second blocker

With one blocker, no internet works while it is unplugged. A second one can take over (pages may then load more slowly at
first), and it copies the first, so you change things in one place. You set it up under _Settings → Second blocker_:

1. Install the second board like the first, and give it [another name](#device-hostname). Both have to be in the same
   home network, with version 1.0.0 or newer. Both need a
   [fixed address](docs/ROUTER_SETUP.md#1-give-the-blocker-a-fixed-address), as the router gives out both.
2. On the first one, the main blocker, make a key. It is shown once.
3. On the second one, select _Follow_ and enter the main blocker's address and the key. Its own rules, devices,
   redirects, profiles and most settings are **replaced**. There is no undo, so save a backup first if you need them.
4. Give your router **both** addresses as DNS servers ([router guide](docs/ROUTER_SETUP.md)).

- **It asks every 5 minutes.** Until then a change may not work yet, as devices use either blocker. Its
  daily list update and planned restart run at least 90 minutes later, so that the two don't restart together.
- **Is the main blocker gone?** The second goes on with what it has, and warns after 24 hours.
- **Change rules, devices, redirects and profiles on the main blocker only.** What you remove there also disappears on the
  second one.
- **To take a child offline, pause the profile on both.** Pausing a profile or all blocking, and allowing a site for a time,
  count on one blocker only. Pausing a single device is copied.
- **Each blocker shows only the lookups it got itself.** Look on both if a site is blocked or a device seems to be
  missing. _Check this device_ may say that some or all lookups went to the other blocker: with two that is normal. If
  all did, check there too.
- **Not copied:** Wi-Fi, passwords, keys, name and address of the blocker, the button and the light, the CPU speed, pauses of profiles or
  of all blocking, rules that end by themselves, the log, and a list file you uploaded (upload it there too).
- **Keep the key to yourself.** Whoever has it can read your rules, device names and profiles, and can change the
  settings of every blocker that follows, also its DNS server. The copies are encrypted; the key itself crosses your
  network unencrypted when you enter it, like the dashboard password.
- **A blocker is lost or given away?** Withdraw the key on the main one, press _Stop following_ on every other one, and pair
  those again with a new key. The reset with **BOOT** doesn't end the pairing.
- Several can follow one, but not in a chain.
- **Update both.** A second blocker that is still on 1.0.0 copies nothing any more, not even rules and bans, while the main
  one has a [pattern](#patterns) or [old answers](#when-no-dns-provider-answers) switched off. It says so, and goes on with what it copied last.

So far this was [tested with one real and one simulated board](#hardware), not with two real ones over weeks.

### Scheduled reboot

The device doesn't need regular restarts. If you want one, for example because your
router misbehaves until clients reconnect, set _Settings → Technical
details → Planned restart_ to _Every day_ or _Every week_ and pick the day and time (device time zone).
The dashboard shows the next one. It waits for the clock to be set, never reboots
twice in one day (also when daylight saving time repeats an hour), skips a day if the
device started less than 10 minutes before, and tries for an hour if it was off or busy at that time. The
reason shows under _Settings → Technical details → Last restart_.

### Patterns

Some trackers use a new name every week. Under _Blocking → Allowed and blocked sites_, `*` stands for anything, dots too:

| You enter          | Fits                                                          | Doesn't fit         |
| ------------------ | ------------------------------------------------------------- | ------------------- |
| `ads*.example.com` | `ads.example.com`, `ads1.example.com`, `x.ads-eu.example.com` | `myads.example.com` |
| `*doubleclick*`    | every name with `doubleclick` in it                           | `double.click.net`  |
| `*.xyz`            | every name that ends in `.xyz`                                | `xyz.example.com`   |

- The page first shows which of the latest lookups fit, and warns if that is a lot. `*ads*` also fits `downloads.example.com`.
- **Allow is stronger than block,** with and without `*`. To keep one site that a pattern blocks, allow its name.
  An allowed site opens everything under it, so with `shop.example` allowed, `*casino*` doesn't block `casino.shop.example`.
- `*.example.com` is the same as `example.com`: a site always covers everything under it.
- Up to 32 patterns to block and 32 to allow, each with at least two letters or digits. There are no regular expressions,
  and none for a single [profile](#profiles-for-some-devices) or for an hour.
- Backups and a [second blocker](#a-second-blocker) have them too. Version 1.0.0 ignores them, and after its next change
  of the same list they are gone.

### DNS rewrites

_Blocking → Redirects_ answers a name with an address or another name, for good or for a set
time. Select _Add a redirect_ and enter the name, where it leads to (an IPv4 address, an IPv6
address or a domain name) and how long: _Always_, or 15 minutes to 24 hours.

**Give your NAS a name:**

1. Give the NAS a fixed address in your router (often called address reservation), for
   example `192.168.1.20`. Otherwise the name points nowhere once the address changes.
2. Under _Blocking → Redirects_, select _Add a redirect_, enter `nas.home` and that address,
   leave _Always_ and select _Save_.
3. Open `http://nas.home` on a device that uses the blocker for DNS (add the port if your NAS
   needs one, such as `http://nas.home:5000`). Type the `http://` too, or the browser may
   search for the name instead.

The same works for a printer or any other device. Good endings are `.home`, `.lan` and
`.home.arpa`; `.local` doesn't work, as devices look such names up without DNS.

| You enter                                    | Clients get                                                              |
| -------------------------------------------- | ------------------------------------------------------------------------ |
| `nas.home` → `192.168.1.20`                  | `A 192.168.1.20`; AAAA and other types get an empty answer               |
| `nas.home` → `fd00::20` (as well)            | `AAAA fd00::20` too: a name can have one IPv4 and one IPv6 answer        |
| `*.staging.example.com` → `test-server.home` | every subdomain (not the name itself) gets a CNAME to `test-server.home` |
| `yt.home` → `restrict.youtube.com`           | a CNAME plus the target's real addresses, looked up over encrypted DNS   |

- An exact name beats a wildcard; the longest wildcard wins. A name gets addresses or
  an alias, not both, and an alias chain (followed through your other rewrites) may be
  at most 8 names long; loops are refused when you add them.
- Adding the same name and kind again replaces its answer and its time, also of a permanent
  one.
- Names the device answers itself (`localhost`, `.local`, private reverse lookups,
  `resolver.arpa`, the Firefox/iCloud canaries) can't be rewritten. `nas.lan` and
  `*.home.arpa` can: a rewrite wins over the local "no such name".
- Rewrites survive a restart. Permanent ones work right away; those with an end come back
  once the clock is synced (NTP), minus the time the board was off.
- Permanent ones are in the [settings file](#backup-and-restore), the others are not.
- Firmware up to v0.10.0 doesn't know permanent rewrites and can lose them: export your settings before you go back to it.
- If some saved rewrites can't be read (a flash error), the others work, but nothing
  can be changed, and a settings file is exported without them. Restart the board first. If that doesn't help,
  `POST /api/rewrites/reset` (same `curl` as below, without fields) starts again with what could be read, or import a
  settings file that has rewrites. Both lose the rest, rewrites with an end included.
- Scripts: `curl -u admin:<password> -H 'X-Requested-With: adblock' -d d=nas.home -d t=192.168.1.20 -d m=60 http://s3adblock.local/api/rewrites/add`
  (`m` = minutes, 1 to 1440, or 0 for good; `/api/rewrites/remove` takes `d` and `t`).

### Device names and bans

A name says more than `192.168.1.23`. Under _Devices_, tap a device, then _Name_; the kind of
device sets its icon. _Pause_ there is the ban: the device gets no answers until you resume it.
With a command:

```bash
curl -u admin:<password> -H 'X-Requested-With: adblock' -d ip=192.168.1.23 --data-urlencode "name=Dana's phone" -d type=phone http://s3adblock.local/api/devices/set
```

- `ip` or `mac` says which device; it must have asked the board for a name before. `name` has up
  to 32 characters, all of which can be seen; an empty one without `type` removes it. `type` is optional: `phone`,
  `tablet`, `laptop`, `tv`, `speaker`, `console`, `camera`, `printer`, `watch`, `smart` (smart home) or `other`. Up to
  96 devices.
- Names and bans belong to the device's hardware (MAC) address, so they stay when your router
  gives it another IP address. A device that gets the old address is free within 2 seconds. If the board doesn't know
  the hardware address of a banned device yet, its first lookups pass: usually for 0.2 s, in bad cases for 2 s or more.
- A ban isn't a lock: who changes the hardware address of a device escapes it. Phones can do that
  in their Wi-Fi settings (_private address_). They normally keep one address per network; if yours changes it
  regularly ("rotating" or "non-persistent"), it appears as a new device, without its name or ban. Turn that off
  for your home network.
- **Behind a repeater or a second router** a ban or name can count for an IP address instead of the device, and for a while the
  wrong device can be blocked. Give the banned device a fixed address in your router, and read
  [what else to know](docs/ROUTER_SETUP.md#8-bans-and-names-behind-a-repeater).
- If you go back to v0.10.0, names are ignored and bans apply to the last known IP address, whichever device has it
  now. Behind a repeater that can be the wrong one, and v0.10.0 keeps it if you change any ban.
  Check your bans, also after coming back.
- If the saved bans can't be read completely, those that could be read still apply. The others don't:
  **a banned device may be online again.** `bansIncomplete` in `/api/stats` and `bans_incomplete` in
  `/api/health` say so, and bans can't be changed or exported meanwhile. A ban can also be on the **wrong
  device**, whoever has the last known IP address now. Restart the board first. If that
  doesn't help, import a settings file, or start again with those that could be read; the others are lost:
  `curl -u admin:<password> -X POST -H "X-Requested-With: adblock" http://s3adblock.local/api/bans/reset`.
  Then look through your bans, both for devices that are missing and for wrong ones.
- If the saved names can't be read, the dashboard says so (`devicesIncomplete` in `/api/stats`).
  Restart the board first. _Start again_ under _Devices_ (`POST /api/devices/reset`) starts again with those that could be read; the others are lost.

### Names the blocker finds

A device without a name from you shows the one it gives itself, and what kind of device it seems to be.
A name or kind that you choose always counts more.

- **How:** many devices send a name when they join the Wi-Fi. The blocker also asks your network once a
  minute who offers one of nine services, such as AirPlay, Chromecast or printing. Nothing of this leaves your home.
- **Not every device has a name.** Some say nothing, or only that they are an "ESP device" or "Android". A device
  can take until it joins the Wi-Fi again. Behind a second router or a repeater the blocker often can't tell who it is,
  or shows the repeater's name.
- **The kind is often a guess:** Android counts as a phone, Windows as a computer, a small Linux device as smart home.
- **Private addresses:** a phone that uses a new one appears as a new device, and may be listed twice.
- **It is only what the device says.** Any device at home can claim any name. So a found name changes nothing but
  the display: no ban, profile or rule goes by it, and it isn't in backups. Is one wrong? Give the device a name yourself.
- **To switch it off:** `find_names=0`. That also deletes what was found:

```bash
curl -u admin:<password> -H 'X-Requested-With: adblock' -d find_names=0 http://s3adblock.local/api/config
```

In `/api/stats` the found values are `found` and `foundType`, next to your own `name` and `type`.

### Is it working?

_Home → Check this device_ tells whether the lookups of the browser in front of you arrive just now, and
what else is in the way: a pause or bedtime of this device, no blocklist, or a second DNS server.
(Scripts: `POST /api/check/start`, then `GET /api/check?id=…`.) The browser asks for six names that
are used only once. If its lookups bypass the blocker, GitHub Pages gets these random
names instead, and with them, as with any request, your public address and the type of browser.

### Profiles for some devices

A profile limits the devices you put in it; all others are at _Everyone_, without limits. There are up
to 8 profiles for 96 devices. _Devices → New profile_ makes one; only a name is needed. The page then shows for
each profile whether it has internet, until when, and a button to pause it.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/family-dark.png" />
  <img src="docs/img/family-light.png" alt="The Devices page: the profiles Kids and Living room, each with internet until its bedtime, their devices, what is blocked, and a button to pause" width="100%" />
</picture>

A profile can have:

- **Bedtimes**: no internet on the days and between the times you choose. They start once the blocker
  knows the time, so after a power cut the internet can be open for a moment.
- **Blocked services**: YouTube, TikTok, Roblox, ChatGPT and others.
- **Safe search** for Google, Bing, DuckDuckGo, Brave, Ecosia and Pixabay, and YouTube's restricted mode
  (_Filtered_ or _Strictly filtered_).
  If you made a DNS rewrite for such a name, your rewrite counts instead.
- **Rules of its own**: allow or block a domain for these devices only.
- **A pause**: no internet for a while, or until you end it. If a bedtime runs by then, it goes on.

Pausing ad blocking doesn't lift these limits. A change applies to new lookups at once, but devices with a
profile keep answers for up to a minute, and films, games and calls that are running can go on for a while.

**What this can't do.** It makes breaking the rules harder, not impossible: use the parental controls of the phone or
tablet too.

- **Mobile data**: the limits hold in your Wi-Fi only. During a bedtime a phone may switch to mobile data
  by itself. Limit that on the phone or with the operator.
- **Ways around it**: a VPN, secure DNS in a browser, or an app that brings its own addresses (Telegram,
  for example) gets past the blocker.
- **Private Wi-Fi address**: if a phone changes its address, it is back at _Everyone_. Turn that off for
  your Wi-Fi in the phone's settings.
- **iCloud Private Relay** is off for devices with a profile, because it would get past its limits. Other relays
  are not recognised.
- **Other search engines** (Yahoo, Qwant, Yandex and more) are not filtered. Block them with a rule.
- **Calls over Wi-Fi** of the mobile operator stay open in a bedtime, but not every operator uses the
  standard names. Try a call yourself, and don't rely on Wi-Fi for emergency calls.
- **Alarms and messages**: in a bedtime or pause apps get no messages, and alarm or health apps that need
  the internet stop too. Leave such devices at _Everyone_.
- **School**: blocking Xbox also stops signing in to Minecraft and Minecraft Education. Blocking YouTube
  also stops school videos that come from there. Blocking Facebook stops "Log in with Facebook" and
  Meta's sites for the Quest.
- **Power**: unplugging the blocker stops the internet for everyone.

If the saved profiles can't be read (`"family":{"incomplete":true}` in `/api/stats`), limits may be
missing. Restart the board first. `POST /api/profiles/reset` starts again with those that could be read;
the others are lost. With `storage_unreadable` in `/api/health` as well, no limits are in effect at all and
that reset is refused (507): see `storage_unreadable` under [Troubleshooting](#troubleshooting).

### Help page

`http://s3adblock.local/help` is a small page for people at home who don't have the dashboard password. On it they can

- **pause ad blocking for their own device** for 5 minutes, 4 times an hour. Your own block rules and the
  limits of a profile stay on;
- **ask you to unblock a site**. You allow it for 1 hour or for good, for all devices, or say no. Allowing only works if
  the block list blocks that site. While "1 hour" runs you can still choose "always".

<img src="docs/img/help-dark.png" alt="The help page on a phone: a button to pause ad blocking for 5 minutes, a field to ask for a site, one request that was allowed for an hour and one that waits for the owner" width="260" />

It is **off** until you switch it on under _Settings → Access and setup → Help page_. The address to give to the
people at home is shown there. Requests that wait are counted in the menu of the dashboard; answer them under _Devices → Requests_.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/requests-dark.png" />
  <img src="docs/img/requests-light.png" alt="The Requests card: one site with the buttons Allow for 1 hour, Always allow and No, and one that the limits of the Kids profile block" width="100%" />
</picture>

A device with a profile can only ask, unless you allow the pause in that profile: _Devices → Edit → Help page → May pause ad
blocking for 5 minutes_.

The page needs no login, so everybody in your network can use it. Know this before you switch it on:

- **Programs can press the button too.** Malware on a device could pause the block list for that device, up to 20 minutes
  an hour.
- **Devices behind a second router share one address,** and so one pause and one limit of 4.
- **A new hardware address is a new device**, without a profile and with new pauses. See _Private Wi-Fi
  address_ [above](#profiles-for-some-devices).
- **Never forward the blocker's port in your router.** The page only answers private addresses and refuses the
  router's own one, but the blocker isn't made to be reached from the internet.
- **Name your devices.** Half of the places are kept for devices with a name or a profile. A strange device can take
  all the others, again and again: then devices without either can't ask for 2 hours, or pause for an hour. _Clear_ under
  _Devices → Requests_ (shown when two or more wait) frees them, and so does switching the page off and on, which also
  ends pauses.
- **A request can name more than one site.** A rule for `example.com` opens everything below it. The page refuses only the
  better-known names that many owners share, such as `github.io` or `s3.amazonaws.com`: look at the
  name before you allow it.

Requests are kept in memory only: a restart removes them, and they are never in the log or in a settings file. A request that nobody
answers goes after 24 hours (2 hours for a device without a name or profile).

Scripts: `GET /api/help` lists the requests and paused devices, `POST /api/help/answer` (`id`, `name`,
`answer` = `hour`, `always`, `no` or `done`) answers one, and `POST /api/help/clear` removes all, or
with `unknown=1` only those of devices without a name or profile. Both also forget how often such devices
have paused and asked.

### Names that lead somewhere else

Two checks look at where a name leads, not only at the name. Both are switches under _Settings → Protection_.

**Block disguised trackers** (on). A site can give a tracker a name of its own, such as `metrics.shop.example`, that only
leads to `tracker.example`. If that is blocked, by the list, your own rules or a profile, the site's name is blocked too, and
_Activity_ says where it led. **Does a site stop working?** Allow its name there. What a profile blocks stays blocked
for its devices: allow it in the profile. The first 16 names of an answer are checked.

**Refuse names that point into your home** (off). A website can use a public name that points to an address like `192.168.1.1` to reach
your router or other devices through your browser ("DNS rebinding"). The blocker can refuse such names.

- **Before you switch it on:** a public name of your own for a device at home, such as a home server or
  `fritz.box`, stops working until you allow it. The same goes for Tailscale names (`ts.net`), if this blocker looks them up.
  So do programs that find themselves through one, such as Dropbox (`dropboxlocalhost.com`).
- Your redirects, names such as `nas.home` or `nas.lan`, Plex and Synology's direct QuickConnect go on working.
- It stays on while blocking is paused. It doesn't recognise your home's own public addresses.

### When no DNS provider answers

If your internet or all DNS providers are down, the blocker answers from memory with what it last knew, for up to a
day after that answer ran out. So devices still find the servers they used before, and when only the DNS providers fail,
many sites go on working.

- **Never instead of a fresh answer.** It tries the providers first. Once it knows that none can be reached, after a few
  seconds, it answers at once and keeps trying in the background.
- **What you block stays blocked,** also if you blocked it only after the answer was stored.
- **An old answer can be wrong,** if a site moved to another server meanwhile. Devices ask again after 30 seconds.
- _Activity_ calls them _Old answer_. A restart of the blocker clears them.

Switch it off under _Settings → DNS provider → If no provider answers_; for scripts the setting is `stale`.

### Button and light

Both are off until you switch them on under _Settings → Button and light_.

**A short press of BOOT pauses ad blocking** for everybody at home for 5 minutes; another one ends any pause.
Sites you blocked yourself open too; bedtimes, profiles and paused devices stay as they are. Keep it short, up to a second: holding it for 10 seconds is the
[reset](#forgot-the-dashboard-password). Anyone who can touch the blocker can do this. It does nothing in the first 10 seconds after
a start, while the blocklist is updated, and after 6 pauses in 10 minutes.

**The light on the board** goes by its rhythm:

| Light                | Meaning                                                                                |
| -------------------- | -------------------------------------------------------------------------------------- |
| Steady green         | It works                                                                               |
| Slow yellow blinking | Blocking is paused                                                                     |
| Quick red blinking   | A problem: no Wi-Fi, no DNS provider, no blocklist, or its storage or DNS doesn't work |

You can also have it light up for problems only. **It may stay dark although all is well:** not every board has this
light, some need a solder bridge marked _RGB_, and on newer DevKitC-1 boards it is on pin 38 instead of 48 (choose
it under _Technical details_). On some boards red and green are swapped.

### Why is this blocked?

A site is broken: open it again, then look for its name under _Activity → Blocked_ and select
it. The dashboard says what decides about the name and offers _Allow for 1 hour_ or _Always
allow_.

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/img/activity-dark.png" />
  <img src="docs/img/activity-light.png" alt="The Activity page: the lookups, and beside them why app-measurement.com was blocked, with the buttons Allow for 1 hour and Always allow" width="100%" />
</picture>

Scripts can ask and allow too:

```bash
curl -u admin:<password> 'http://s3adblock.local/api/why?name=x.ads.example.com'
# {"name":"x.ads.example.com","client":"","outcome":"blocked","by":"blocklist","rule":"ads.example.com","next":null}

curl -u admin:<password> -H 'X-Requested-With: adblock' -d list=allow -d d=ads.example.com -d s=3600 http://s3adblock.local/api/rules/add
# ads.example.com is allowed for 1 h
```

- `by` names what decides: `local` (names the board always answers itself), `ban`,
  `rewrite`, `paused`, `allow`, `allow_until`, `block` (your own rules), `blocklist`,
  `private` (`.lan` and the like), `own` (the board's own lookups), `rebind` (a public name that points into your
  home), `no_address` (the DNS provider answered `0.0.0.0`; it may block the name itself) or `none`. `rule` is the
  domain that matched, and `next` what would decide without it: a name can be in your own
  block rules and on the blocklist. Add `client=192.168.1.20` to include that device's ban.
- `leadsTo`: the name itself isn't blocked, but it [leads](#names-that-lead-somewhere-else) to this name, which `by` and `rule`
  are about; with `rebind` it is the address. `"noAnswer":true`: the blocker has no answer for the name in memory, so it
  can't say where it leads. It sends no lookup to find out.
- `s` is the time in seconds, 60 to 86400; without it the rule stays for good. It covers
  subdomains, like every rule. Up to 32 at a time; `/api/rules/remove` (`list=allow`, `d`)
  ends one early. The answer says what now applies, also when something else is stronger.
- A restart doesn't extend the time: the rule comes back once the clock is synced, or ends if the clock wasn't synced
  when you added it. Not in backups.
- `"rulesOff":true` in the answer: the device left your rules off after a failed start (the
  dashboard has a button that loads them). Rules with an end are off with them.
- `"profilesIncomplete":true`: the saved profiles couldn't be read completely, so a limit may be missing.
- `"bansIncomplete":true`: the same for the saved bans, so a ban may be missing or on the wrong device.

### Stricter blocklists

Three lists are rebuilt every day. Choose one under _Blocking → List updates → Choose_. If the new one can't be
loaded, the old one goes on, and the page offers both ways out. In scripts, set its address (`POST /api/blocklist/settings` with `u=…`, empty for Light):

| List     | Address: `https://denzilrdz.github.io/esp32-s3-adblock/…` | Names (Dec 2026) | Made from                                      | What may stop working                                                                                                 |
| -------- | --------------------------------------------------------- | ---------------- | ---------------------------------------------- | --------------------------------------------------------------------------------------------------------------------- |
| Light    | `blocklist.bin` (default)                                 | 181,000          | StevenBlack + Hagezi Light                     | Rarely anything. Some ad and "deal" links don't open                                                                  |
| Balanced | `blocklist-balanced.bin`                                  | 261,000          | Light + Hagezi Pro                             | Now and then a site or a link. Also stops more tracking, crash reports of apps and fake shops                         |
| Strong   | `blocklist-strong.bin`                                    | 398,000          | Balanced + Hagezi Pro++ + Hagezi's threat list | More often a site, a link in a newsletter, part of an app or a shop's checkout, so you'll need an allow rule at times |

The big messaging, shopping and payment sites themselves are kept off all three lists.
Strong also blocks services that check visitors and payments for fraud or bots
(`forter.com`, `signifyd.com`, `riskified.com`, `js.datadome.co`): if a checkout or login page
hangs, allow those first. If something breaks, allow that name, or go back one step. Hagezi's strictest list (Ultimate)
isn't used, because it limits parts of WhatsApp, Messenger and Facebook. For scripts:
`lists.json` at the same address has the count, size and build time of each list.

### Your own blocklist

```bash
python3 tools/build_blocklist.py my.bin                       # default sources
python3 tools/build_blocklist.py my.bin hosts.txt https://...  # hosts files, domain lists, AdGuard ||rules^
```

Upload `my.bin` under _Blocking → List updates → Use your own list_, or host it on HTTPS and
set it as the address of the list (_Change_). Up to 900,000 names fit. Above about
550,000, an updated list may not fit into memory beside everything else: it is then read from flash,
which is slower, until the next restart. The dashboard says so and offers the restart.

An uploaded list stays, also across restarts, and daily updates are off. _Update now_, or saving a different list URL
(also by importing settings), goes back to the URL and downloads its list.
An uploaded file isn't part of a backup. A list uploaded with v0.10.0 or older has to be uploaded again after the update,
or a daily update replaces it.

## For scripts and monitoring

### Home Assistant and Prometheus

Both can show how much is blocked, whether lookups are encrypted and whether something is wrong. Make a read-only key
under _Settings → Access and setup_ and follow **[the guide](docs/HOME_ASSISTANT.md)**, which has everything to copy. The key opens
`/api/summary` and `/metrics`, nothing else: totals only, no devices or names.

To pause blocking from there as well, make a **pause key**. It can pause blocking for up to 24 hours, turn it on again and see whether
it is on, nothing else. With two blockers, a pause counts only for the one that is asked.

### Counters for the charts

`GET /api/history` (login needed) returns the totals of each hour of the last 8 days and of the 30 days before today, and for
today the lookups per device and the 10 most blocked names:

```bash
curl -u admin:<password> http://s3adblock.local/api/history
```

- `hours`: start (unix time), all lookups, blocked, answered from memory, sent on, and the summed
  answer times of these three in milliseconds. Hours in which the board was off are missing.
- `days`: number of the day (days since 1 January 1970, by the blocker's time zone), all lookups, blocked, how many
  hours of the day are known, and how many it had (23 to 25). Fewer known hours mean that the board was
  off or not set up yet for the rest. Gaps of less than about 2 hours may not show: an hour is known if the board was
  on at any time in it, and after a power cut up to an hour of counts is missing. Days without a known hour are missing.
- `today`: `devices` and `top` (most blocked names), counted since `since`: midnight, or later if
  the board started, the log was cleared or its setting changed after that. Up to 256
  different blocked names a day the counts in `top` are exact. With more they can be too low, but
  never too high, and a rare name may be missing.
- The hourly and daily totals are saved and survive a restart. Names and devices are kept in memory only and
  follow the query log setting below.

### Query log

The board remembers the last ~4,800 queries: who asked for what, and whether it was
blocked, cached or forwarded. It is kept in memory only (a restart clears it) and needs
the dashboard login. _Activity_ shows it; scripts can read it too:

```bash
curl -u admin:<password> 'http://s3adblock.local/api/log?outcome=blocked&limit=20'
```

| Parameter | Returns only                                                                            |
| --------- | --------------------------------------------------------------------------------------- |
| `client`  | queries from the device with this IPv4 address, also at the addresses it had before     |
| `q`       | names that contain this text                                                            |
| `outcome` | `blocked`, `banned`, `rewritten`, `local`, `cached`, `forwarded` or `failed`            |
| `since`   | records newer than this sequence number (poll with the last `newest`)                   |
| `before`  | records older than this one (next page: the last `seq` you got, while `more` is `true`) |
| `limit`   | at most this many, 1 to 100 (default 50)                                                |

The answer lists `records`, newest first, each with `seq`, `ageMs`, `client`, `name`,
`qtype` (the DNS type number), `outcome`, `rcode` and `ms` (time to answer). Some records have `by`: `profile` (a
limit of the device's profile), `closed` (its bedtime or pause), or `cname`, `rebind` and `no_address` for [where a name
leads](#names-that-lead-somewhere-else), or `stale`: an [old answer](#when-no-dns-provider-answers), as no DNS provider answered. `leadsTo` is the name or address it leads to, if that decided. When `reset`
changes, the log was cleared or the board restarted: start again without `since`.
`available` is `false` if the board had no memory for the log.

To keep less, choose _No devices_ or _Nothing_ under _Settings → Privacy_ (`qlog` = `anon` or
`off` for scripts). This erases what was
recorded so far and needs no restart; _Clear_ there (`/api/log/clear`) only erases. Both also apply to today's
devices and most blocked names; the hourly and daily totals stay:

```bash
curl -u admin:<password> -H 'X-Requested-With: adblock' -d qlog=anon http://s3adblock.local/api/config
curl -u admin:<password> -H 'X-Requested-With: adblock' -X POST http://s3adblock.local/api/log/clear
```

### Health check for monitoring

`GET /api/health` needs no password, so an uptime monitor can poll it every few
minutes without holding the admin login. It returns a small JSON object and changes
nothing (`GET` only):

```json
{
  "ok": true,
  "issues": [],
  "version": "0.8.0",
  "uptimeS": 12345,
  "blocking": true,
  "blocklist": {
    "entries": 812345,
    "lastOk": true,
    "successAgeH": 5,
    "nextUpdateInH": 17,
    "lastResult": "ok"
  },
  "upstream": { "encrypted": true, "plainFallback": false },
  "heapBlock": 51234,
  "heapMin": 40000,
  "rssi": -58,
  "timeSynced": true,
  "restartCause": "poweron",
  "dns": {
    "queries": 1000,
    "blocked": 150,
    "forwarded": 300,
    "cached": 540,
    "servfail": 2,
    "udpDropped": 0,
    "rateLimited": 0,
    "answerMsAvg": 1.4,
    "upstreamMsAvg": 45.6
  },
  "cache": { "hits": 540, "entries": 900 },
  "heapFree": 140000,
  "psramFree": 2000000,
  "sockets": { "used": 9, "max": 16 },
  "fsUsedPct": 31,
  "tempC": 47.3,
  "wifiReconnects": 0,
  "bootCount": 12,
  "crashCount": 1,
  "livenessOk": true,
  "otaPending": false,
  "otaRolledBack": false,
  "build": "a1b2c3d"
}
```

Counters (`dns.*`, `cache.hits`, `wifiReconnects`) are totals since the last boot;
compute rates on your side. `bootCount` and `crashCount` are kept across restarts.
`answerMsAvg` is how long the board takes to answer (cache hits, blocked names and
forwarded queries alike) and `upstreamMsAvg` how long the encrypted upstream takes on
cache misses, each averaged over the last 5 minutes (at most 256 answers; `0.0` with
none). `udpDropped` counts queries the board discarded (malformed, non-LAN sender), not those
lost when the network stack's receive buffer (normally 16 packets) overflows. `rateLimited` counts queries refused because one
client had too many in flight, or from a banned client. `fsUsedPct` (measured every 10
minutes) is `null` right after boot, `tempC` is `null` if the sensor can't be read,
`successAgeH` is `null` and `nextUpdateInH` is `-1` until the clock is synced;
`nextUpdateInH` is also `-1` with an uploaded blocklist, which has no scheduled updates.
`build` is the git commit the firmware was built from.

`ok` is `true` when `issues` is empty. Alert on `ok == false` and show `issues`:

| Issue                     | Meaning                                                                                    |
| ------------------------- | ------------------------------------------------------------------------------------------ |
| `blocking_off`            | Blocking is paused                                                                         |
| `blocklist_empty`         | No blocklist loaded                                                                        |
| `blocklist_on_flash`      | The list is read from flash: it blocks, but answers take longer until a restart            |
| `blocklist_stale`         | No list update for over 48 h (needs a synced clock; not for an uploaded list)              |
| `blocklist_update_failed` | The latest list update failed (not for an uploaded list)                                   |
| `plain_fallback`          | DNS is going out unencrypted (plain fallback)                                              |
| `upstream_down`           | No encrypted upstream is working                                                           |
| `heap_low`                | Largest free RAM block under 32 KB (a new TLS connection may fail)                         |
| `crashed`                 | The last restart was a crash or watchdog reset                                             |
| `clock_unsynced`          | Clock still not synced 10 min after boot                                                   |
| `wifi_weak`               | Wi-Fi signal below -80 dBm for some minutes, until it is above -75 dBm                     |
| `dns_slow`                | Answers took over 200 ms on average (5 min, at least 20 answers)                           |
| `socket_pressure`         | 14 or more of the 16 network sockets in use                                                |
| `queries_dropped`         | 10 or more queries discarded or refused in the last 10 minutes                             |
| `fs_low`                  | Not enough flash left to download the next blocklist                                       |
| `temp_high`               | Chip above 80 °C                                                                           |
| `task_stalled`            | A watched task stopped making progress (the board restarts itself soon after)              |
| `ota_rolled_back`         | A firmware update was rolled back since the last boot                                      |
| `rules_off`               | Custom rules are off after a failed start (still stored; load them again on the dashboard) |
| `rules_incomplete`        | Custom rules, or allow rules with an end, could not be read completely                     |
| `storage_unreadable`      | The flash storage can't be read, so there are no lists (see below)                         |
| `dns_down`                | The blocker doesn't answer lookups at all; it tries to start again every 10 seconds        |
| `profiles_incomplete`     | The saved profiles could not be read completely: limits of devices may be missing          |
| `bans_incomplete`         | The saved bans could not be read completely: a banned device may be online again           |
| `follow_stale`            | This blocker follows another one and has had no copy from it for a day                     |
| `rewrites_incomplete`     | The saved DNS rewrites could not be read completely: some may not apply                    |

With `storage_unreadable`, `storage` in `/api/stats` says more. `unreadable`: nothing on it was erased.
`broken`: erasing it, at the first start or because you asked for it, failed too; the flash is
probably defective. In both cases a different blocklist address is refused. With `unreadable`, a list you
uploaded is still in use if the storage can be read again after a restart.

The response never includes client addresses, names, settings, URLs or crash
details, but anyone on your network can read it (firmware version and build
included). Example: `curl http://s3adblock.local/api/health`.

## Privacy

The blocker sees which sites every device in your home looks up. This is what it keeps and
who can see it:

- **On the blocker, until it restarts:** the last 4,800 or so lookups (which device asked for
  which name, and when), and today's most blocked names. For each device also its IP
  addresses, its MAC address and how many lookups were allowed and blocked. Reading this needs the dashboard password. You can leave the
  device addresses out of the log or turn the log off under _Settings → Privacy_. That covers the most blocked names and today's lookups per device too.
- **On the blocker for 8 days, also after a restart:** how many lookups there were in each hour,
  how many were blocked, and how long answers took. No names or devices; kept whatever you choose for the log.
- **On the blocker, also after a restart:** how many lookups there were on each of the last 40 days it was on (30 are shown), and how many
  were blocked. Also without names or devices, and kept whatever you choose for the log.
- **On the blocker, also after a restart:** settings, rules, banned devices, the names you
  gave devices (both with MAC and last IP address), DNS rewrites and the Wi-Fi password. Somebody who has the blocker in hand could read out the Wi-Fi password; of the dashboard password it keeps only a hash.
  [Erase the blocker](#stop-using-the-blocker) before you give it away.
  Also the [names it found](#names-the-blocker-finds) of up to 88 devices, with their MAC addresses, unless you switch that off.
- **After a crash:** a technical crash record, which also survives a restart. It can contain a
  few names looked up at that moment, which only somebody with the blocker in hand can read.
- **For whoever has the read-only key,** if you made one: [totals](docs/HOME_ASSISTANT.md) without names or devices. They
  still show when much is looked up, so roughly when somebody is at home. Whoever has the pause key sees only whether blocking is on, and how long a pause still lasts.
- **On a second blocker,** if you set one up: a copy of your rules, devices, redirects, profiles and most settings.
- **In a backup file:** settings, the blocklist's address, rules, banned devices and device
  names (with their addresses), profiles with their devices, and permanent DNS rewrites. Not in it: passwords, keys, Wi-Fi details, the blocker's name and a static IP.
- **Cloudflare or Quad9**, or the DNS provider you set, receive the lookups that the blocker
  can't answer itself. They are encrypted, so your internet provider can't read them. It can
  still see that you use such a provider, and which servers your devices then connect to.
  Only if no encrypted connection works do lookups go out unencrypted; you can turn that off
  under _Settings → DNS provider → If encryption fails_.
- **This project** gets nothing from your blocker. The daily blocklist and the updates come
  from GitHub, which sees your internet address, as any website does. The blocker gets the
  time from Cloudflare's time servers or `pool.ntp.org`.
- **Anyone on your home network** can open the login page and the
  [health check](#health-check-for-monitoring), which shows the version and totals but no
  sites or devices. The dashboard's connection isn't encrypted (see [Limitations](#limitations)).

Tell the people in your home that lookups are logged.

## Updating firmware

- **From the dashboard:** it checks for a newer release when it opens (versions before 0.2.0: _Device → Check for
  updates_). _Settings → Update → Install_ fetches it into the
  browser from this project's GitHub Pages site, checks its SHA-256 and installs it. Settings, Wi-Fi and the blocklist are kept.
- **Manual file:** _Settings → Update → Use a file_ with
  **`firmware-esp32s3-vX.Y.Z.bin`** from a [release](https://github.com/denzilrdz/esp32-s3-adblock/releases) (not the larger
  `factory-…` image, which is for first installs; the board rejects it). v0.1.0 can't update itself this way: install v0.1.1 or
  later over USB once (see the [changelog](CHANGELOG.md)).
- **A file without this project's signature,** such as your own build or version 0.10.0 and older: _Use a file_ takes it after a
  question. Don't install one that you got from somebody else. And a release from 1.0.0 on always has a signature: without one, it was changed.
- **Over the network:** set `OTA_PASS` (10+ characters) in `secrets.h`, then
  `pio run -e esp32s3 -t upload --upload-port s3adblock.local --upload-protocol espota --upload-flags="--auth=<OTA_PASS>"`.

**Signed updates:** the blocker itself checks that an update from the dashboard was signed by this project and is meant for its
kind of board. A changed file is refused, even if it came from the project's own download page. Not covered: somebody
who has the dashboard password or controls the project's GitHub account, the web installer and USB, updates with `OTA_PASS`,
and the update from 0.10.0 or older, which can't check signatures.

New firmware has to prove itself: it is kept once Wi-Fi is up, DNS runs and the dashboard answers, for a
minute. If it crashes, the device goes back to the previous version at once. Without Wi-Fi or DNS it does so after 5
minutes, or 10 if it never finishes starting. Until the check is over, don't unplug it: that undoes
the update too. The dashboard refuses changes that need a restart meanwhile, and a reset with **BOOT** waits
for up to 10 minutes. If nothing happens by then, hold it again.

## Stop using the blocker

1. In your router, set DNS back to automatic, or to what you wrote down before. If you turned
   off IPv6 or its DNS for the blocker, turn that on again.
2. Set up the router in another way, such as DNS typed into each device? Undo that too: see
   the [router guide](docs/ROUTER_SETUP.md#7-stop-using-the-blocker).
3. Reconnect your devices, so they pick up the change: turn their Wi-Fi off and on, or unplug
   the network cable for a moment.
4. Now unplug the blocker.

**Giving it away?** Erase it after these steps, or the next owner gets your Wi-Fi password and
rules: open the [web installer](https://denzilrdz.github.io/esp32-s3-adblock/), install again
and tick **Erase device**. It then starts like new. (_Settings → Network → Wi-Fi → Change_ and the **BOOT** button
are not enough: your rules, device names and settings stay.)

## Troubleshooting

### No internet at home?

Only a phone at hand? Take a screenshot of these steps first: the router page opens only over
your home Wi-Fi.

1. Unplug the blocker, wait 10 seconds and plug it in again. Wait 2 minutes.
2. Still nothing? Join your home Wi-Fi and turn mobile data off for now. Open your router by
   its number address, such as `http://192.168.1.1`. This works without internet. Your phone's
   Wi-Fi settings show the address as _Router_ or _Gateway_. The password is often on a label
   on the router.
3. Set the router's DNS back to automatic, or to what you wrote down, and save.
4. Turn Wi-Fi off and on on your devices. If you typed the blocker's address into a device by
   hand, set its DNS to automatic there.

Still no internet? Then the blocker is probably not the cause: turn mobile data on again and
contact your internet provider.

### Forgot the dashboard password?

Reset it with the **BOOT** button on the board. No computer is needed. This removes the
password, the read-only key, the pause key, the Wi-Fi details and a static IP. Rules, device names, banned devices, lists, all
other settings and the pairing with a [second blocker](#a-second-blocker) stay.

**Did somebody else know the password?** Then also press _Withdraw the key_ or _Stop following_ under _Settings → Second
blocker_ if you have two, and check the DNS provider, redirects and rules. Or start afresh with the
[web installer](#1-install-it-on-the-board) and _Erase device_.

1. While the blocker is running, hold **BOOT** (not **RST**) for 10 seconds, then let go. Let go
   within 30 seconds, or nothing happens. Until you let go, the blocker works as usual. Unplug a
   computer from the blocker first: a program that uses its USB port can press this button too.
2. The blocker restarts and opens its setup network. From now until you finish, it answers no
   DNS: devices that use it have no internet.
3. Do the [Wi-Fi setup](#2-connect-it-to-wi-fi) again and choose a new password.
4. The page then asks for one short press of **BOOT**. Check that it shows your Wi-Fi, then press.
   You have 2 minutes. This keeps somebody nearby from taking over the blocker. Don't press if the
   seconds on the page don't count down, or if it says that someone else is already finishing the
   setup: wait 2 minutes and try again. Look for a second setup network with the same name first: somebody nearby could
   fake one.
5. Check that the blocker still has the address your router uses as DNS, as in
   [step 4](#4-point-your-network-at-it). With a new router, also check your
   [bans](#device-names-and-bans): some count for an IP address, which may belong to another device
   now.

Is the setup always busy, or is the button broken? Set the blocker up in another place or later. Or
[install it again](#1-install-it-on-the-board) over USB with _Erase device_ ticked: that also removes
your rules, bans and device names.

No setup network after a minute? Then the hold was too short or too long, or the blocker was just
updating its list: try again. Did you build the firmware yourself with a password or Wi-Fi in `src/secrets.h`? Those count again after
the reset, as at the [first start](#3-log-in-to-the-dashboard).

### Other problems

| Symptom                                                | Fix                                                                                                                                                                                                                                                                                                                                                                                                                                                                                                       |
| ------------------------------------------------------ | --------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Ads still show on some devices                         | They use another DNS (IPv6, private DNS, hard-coded). Check _Devices_ and [ROUTER_SETUP.md §6](docs/ROUTER_SETUP.md#6-check-that-it-works).                                                                                                                                                                                                                                                                                                                                                               |
| Router set, but nothing is blocked                     | Devices keep their old DNS setting until they reconnect: turn Wi-Fi off and on on each one (wired: unplug the cable for a moment), or restart the router.                                                                                                                                                                                                                                                                                                                                                 |
| The setup page doesn't open                            | Stay on the `S3-AdBlock-XXXX` Wi-Fi, even if the phone says it has no internet, and open `http://192.168.4.1`.                                                                                                                                                                                                                                                                                                                                                                                            |
| New router or new Wi-Fi password                       | [Reset it with **BOOT**](#forgot-the-dashboard-password). Still get into the dashboard? _Settings → Network → Wi-Fi → Change_ keeps the password. With a new router, also do [step 4](#4-point-your-network-at-it) again.                                                                                                                                                                                                                                                                                 |
| A site stopped working                                 | Look for its name under _Activity → Blocked_ and allow it. It can be one that [leads to a tracker](#names-that-lead-somewhere-else).                                                                                                                                                                                                                                                                                                                                                                      |
| No internet, and you have a repeater or a mesh         | With several access points of one name the blocker joins the strongest when it starts, and stays there while the connection works. A repeater without internet can be the strongest: switch it off, then restart the blocker.                                                                                                                                                                                                                                                                             |
| Weak Wi-Fi signal                                      | Move the blocker closer to the router or an access point, then restart it, so that it chooses again.                                                                                                                                                                                                                                                                                                                                                                                                      |
| No setup network after a power cut                     | That is intended. Once the blocker has joined a network, it waits for that one and tries again every 5 to 30 seconds.                                                                                                                                                                                                                                                                                                                                                                                     |
| Dashboard says **Lookups are not encrypted right now** | Ports 853 and 443 to 1.1.1.1/9.9.9.9 fail from your network. Check with `kdig @1.1.1.1 +tls example.com` from a computer.                                                                                                                                                                                                                                                                                                                                                                                 |
| A standby upstream shows **down**                      | Usually left over from a short outage: standbys are only used when the active one fails. Select _Settings → DNS provider → Connections → Show_, then _Test all_.                                                                                                                                                                                                                                                                                                                                          |
| "clock not synced" stays                               | NTP (UDP 123) to 162.159.200.1 / pool.ntp.org is blocked; the daily update waits for the clock.                                                                                                                                                                                                                                                                                                                                                                                                           |
| Blocklist "invalid list"                               | The URL isn't a format-v2 file (`tools/build_blocklist.py` output), or the download was cut off. The old list stays active.                                                                                                                                                                                                                                                                                                                                                                               |
| Dashboard asks to log in again                         | Normal after 24 h, 30 min after closing the tab, or after a password change. Right after updating from v0.2.5, reload the tab once.                                                                                                                                                                                                                                                                                                                                                                       |
| Can't log in, "too many failed logins"                 | Wait (30 s to 5 min) or use another device.                                                                                                                                                                                                                                                                                                                                                                                                                                                               |
| The board isn't in the installer's list                | Use a USB cable that carries data. If the board's LED stays off, turn the USB-C plug over (some boards work one way round only). **Windows:** if Device Manager shows a device with a yellow mark, install the driver for the USB chip on your board (often CP2102 or CH343); close the installer's list without picking anything and it shows the links. **Linux:** add yourself to the `dialout` group, then log out and in again.                                                                      |
| Installer can't connect or fails                       | Hold **BOOT**, tap **RST**, release **BOOT**, try again. Close other programs using the port (serial monitors, the Arduino IDE). Does this computer use the blocker for DNS? Connect it to a phone hotspot: the installer needs the internet while the blocker is off.                                                                                                                                                                                                                                    |
| Board boot-loops after flashing                        | Wrong memory type: N16R8 must use `qio_opi` (the `esp32s3` env does).                                                                                                                                                                                                                                                                                                                                                                                                                                     |
| `storage_unreadable` in `/api/health`                  | The board answers DNS but blocks nothing, because it can't read its storage (blocklist, custom rules, redirects, profiles, history). It erases nothing by itself. Unplug it for a few seconds first: if the storage can be read again, everything is back. If not, start with empty storage: `curl -u admin:<password> -X POST -H "X-Requested-With: adblock" http://s3adblock.local/api/storage/reset`. The blocklist downloads again; custom rules come back from a settings file, if you exported one. |
| It restarts at random                                  | Usually power: try another USB cable or charger. The dashboard shows the reason under _Settings → Technical details → Last restart_.                                                                                                                                                                                                                                                                                                                                                                      |

Still stuck? [Ask a question or report a problem](#support).

## Development

```bash
tools/setup-dev.sh        # pinned tools in .venv (uv) + git hooks
pio test -e native        # unit tests on your computer, with sanitizers
tools/coverage.sh         # coverage report
tools/format.sh; tools/lint.sh
```

Reading serial logs, decoding a crash and checking memory:
[.claude/skills/debugging/SKILL.md](.claude/skills/debugging/SKILL.md).

**Forks:**

- Run `tools/make_signing_keys.sh --none` first: it removes this project's public keys. Then make keys of your own with the
  same script, or go on without: such builds accept any firmware, and the release workflow stops.
- Build with `-DUPDATE_BASE_URL=\"https://<you>.github.io/<repo>/\"`, and with
  `-DDEFAULT_BLOCKLIST_URL=\"https://<you>.github.io/<repo>/blocklist.bin\"`, or _Light_ still comes from this project.
- With a domain of your own, also add a DNS record for `*.check.<your domain>` that points at a web server of your own, not at
  GitHub, where others could take over such names
  ([why](docs/ARCHITECTURE.md#510-is-it-working-post-apicheckstart-get-apicheck)).

Contributions are welcome: see [CONTRIBUTING.md](CONTRIBUTING.md) and the
[Code of Conduct](CODE_OF_CONDUCT.md). Changes are listed in
[CHANGELOG.md](CHANGELOG.md).

## Roadmap

Planned (details in [ARCHITECTURE.md §15](docs/ARCHITECTURE.md#15-platform-notes-and-roadmap)):
DNS over IPv6, an optional DHCP server, and certificate date
checks.

## Support

- **Questions, bugs and sites blocked by mistake:**
  [open an issue](https://github.com/denzilrdz/esp32-s3-adblock/issues/new/choose) and pick the
  form that fits. Issues are public, so leave out passwords and anything private.
- **Security problems:** please don't open a public issue. Report them privately as
  described in [SECURITY.md](SECURITY.md).

## Credits

- [M-Abozaid/esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock) by zed:
  the original hash-in-flash blocker this project is built on (MIT).
- [s60sc/ESP32_AdBlocker](https://github.com/s60sc/ESP32_AdBlocker): the original
  "answer 0.0.0.0 on an ESP32" idea (ideas only; no code used).
- Blocklists: [StevenBlack/hosts](https://github.com/StevenBlack/hosts) (MIT) and
  [Hagezi DNS blocklists](https://gitlab.com/hagezi/mirror) (GPL-3.0). The published
  lists are made from them and carry [their licences](installer/lists-license.txt);
  some parts of StevenBlack's list are for non-commercial use only.
- [ESP Web Tools](https://github.com/esphome/esp-web-tools) for the browser installer.
- [Outfit](https://github.com/Outfitio/Outfit-Fonts), the dashboard's font (SIL Open Font License 1.1).

## License

MIT. See [LICENSE](LICENSE) (original copyright retained).

<div align="center">

<sub>If it blocks something it shouldn't, allow it on the dashboard, or
<a href="https://github.com/denzilrdz/esp32-s3-adblock/issues/new?template=blocked_by_mistake.yml">tell us</a> so the default list improves.</sub>

</div>

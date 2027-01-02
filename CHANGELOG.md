# Changelog

All notable changes to this project are documented here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/) and the project uses
[Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [Unreleased]

## [1.1.0] - 2027-01-02

Your internet may fail, your sites less often: the blocker now helps out with what it remembers. You can also block by
pattern, see 30 days, and pause blocking from Home Assistant.

Update from the dashboard (_Settings → Update_). Password, Wi-Fi, settings, rules and devices stay.
**With two blockers, update both:** an older second one may stop copying until you do.

What is different after the update, without you doing anything:

- **Old answers when no DNS provider answers.** The blocker then gives the last answer it knew, up to a day after it
  ran out, instead of an error. What you block stays blocked. _Activity_ shows _Old answer_. Switch it off under
  _Settings → DNS provider → If no provider answers_.
- **The last 30 days on _Home_:** tap _30 days_ above the columns. Only totals are kept, no names or devices. The first
  days are there at once. A hatched day is not fully known.

### Added

- **Patterns:** `*` stands for anything in your allowed and blocked sites, as in `ads*.example.com` or `*.xyz`. Before it
  saves, the page shows which of the latest lookups fit. Up to 32 to block and 32 to allow; allow is stronger.
- **Pause blocking from Home Assistant** and similar programs, for up to 24 hours, with a key of its own: _Settings →
  Access and setup → Pause key_. The [Home
  Assistant guide](https://github.com/denzilrdz/esp32-s3-adblock/blob/main/docs/HOME_ASSISTANT.md#4-pause-blocking) says
  how. It counts only for the blocker that is asked.
- **What’s new in the dashboard:** _Settings → Update_ shows the notes of a new version before you install it, and those of
  the version you have.
- **CPU speed:** 240 MHz as before, or 160 MHz, under _Settings → Technical details_. Thanks to koralatov (#40).

### For scripts

- `days` in `/api/history`, `/api/pause`, the settings `stale` and `cpu_mhz`, `dns.stale` and `cpuMhz` in `/api/stats`,
  `"by":"stale"` in `/api/log`, `adblock_dns_stale_total` in `/metrics`.

### Two blockers, or going back to 1.0.0

- A second blocker with 1.0.0 copies nothing while the main one has a pattern or old answers switched off.
- 1.0.0 ignores patterns, and its next change of the same list removes them. It also ignores the pause key, and holding
  **BOOT** there doesn't remove it: remove the key before you go back.

## [1.0.0] - 2027-01-01

The first stable release. Setup is easier, a forgotten password can be reset without a computer,
you can find out why a site is blocked, and bans stay with a device. Version 1.0.0 follows 0.10.0 directly.

**If you set up the Wi-Fi with version 0.2.2 to 0.10.0, read _Security_ first:** a short check shows
whether you have to do something.

Update from the dashboard (_Device → Firmware → Download & install_). Your password, Wi-Fi, settings, rules,
bans and rewrites stay.

What is different after the update, without you doing anything:

- Names that only lead to a blocked name are blocked as well. If a site stops working, allow its name under
  _Activity_.
- The blocker remembers the last ~4,800 lookups with the device that asked. This stays in its
  memory, needs the login and is gone after a restart. [How to keep
  less](https://github.com/denzilrdz/esp32-s3-adblock#query-log): _Settings → Privacy_.
- It also counts lookups per hour for 8 days and saves these numbers, without names or devices.
- Devices without a name show the one they give themselves. For this the blocker listens when a device joins the
  Wi-Fi, and asks your home network once a minute. [How to switch it
  off](https://github.com/denzilrdz/esp32-s3-adblock#names-the-blocker-finds).
- Bans follow the device instead of its IP address, with exceptions, mostly behind repeaters. The new
  dashboard calls a banned device _paused_.
- Names that end in `.lan`, `.internal` or `home.arpa` are no longer sent on. **If your own DNS
  server knows such names,** turn off _Settings → Technical details → Names at home_. If you had
  turned off _Answer private reverse lookups locally_ in 0.10.0, nothing changes.
- With a repeater or a mesh, the blocker now joins the strongest access point. If a repeater has no internet,
  switch it off and restart the blocker.
- Holding **BOOT** for 10 seconds now also removes the dashboard password and the read-only key, not only the Wi-Fi
  details and a static IP.
- The dashboard looks different, and things have moved: _Home_, _Activity_, _Devices_, _Blocking_ and
  _Settings_. It needs Safari 16.4, Chrome 111, Firefox 113 or newer.

The blocklist address stays the one you chose, and the list is still updated daily, at 02:00 unless
you changed that. **Did you upload your own list file with 0.10.0 or older? Upload it again after the
update,** or a daily update replaces it.

### Security

- **The Wi-Fi setup of versions 0.2.2 to 0.10.0 could lose your Wi-Fi password.** This could happen
  if a network without a password had the same name as yours and looked stronger to the blocker. If
  you typed the name under _Other network_, your password was dropped without a word. If you tapped
  the name in the list, you were not asked for a password. The blocker can then join any open
  network of that name, also a stranger's, which then carries its traffic and can reach its login
  page.
  - **Check:** connect your phone to your own Wi-Fi, the one with a password, and open the dashboard.
    If it opens, you are not affected and have nothing to repair. It doesn't open? Look for
    `s3adblock` in your router's list of devices and open its address. If it is listed there, you are
    not affected either. (Only if your router also has an open network of the same name, this check
    says nothing: then repair.)
  - **Signs that you are affected:** the setup seemed to work, but the dashboard doesn't open and your
    router doesn't list the blocker as connected, or the setup network came back although the
    password was right.
  - **Don't join an open network with your Wi-Fi's name to look for the blocker,** and don't log in
    there.
  - **Repair: an update alone doesn't help. Set up the Wi-Fi again.** Until you finish, devices that
    use the blocker have no internet. A static IP is removed.
    - _Version 0.10.0, and your network's name is visible:_ hold **BOOT** for 10 seconds while the
      blocker runs, then let go. If the network `S3-AdBlock-XXXX` is already there, skip this. Tap
      your network in the list. **It must ask for the Wi-Fi password. If it doesn't, stop** and use the
      web installer. Update once the dashboard opens in your own Wi-Fi.
    - _An older version, a hidden network, or you don't know the version:_ use the [web
      installer](https://denzilrdz.github.io/esp32-s3-adblock/) with a computer and a USB cable. It
      installs the new version and removes the password, the Wi-Fi details and all settings. Rules,
      bans and rewrites stay unless you tick _Erase device_.
  - Afterwards, check that the blocker still has the address your router uses as DNS.
  - **Did you log in to the dashboard while the blocker was in another network?** Choose a new
    dashboard password after the repair.
- The setup never joins an open network in place of yours when you entered a password, and says so
  before it joins one without a password.
- Restoring a backup asks first if the file brings another blocklist address or another DNS server of its
  own, or new or changed redirects, and names them. Such a server would see every lookup and could change
  the answers; one redirect is enough to send a site to a wrong address.
- A settings file that has a section twice is refused: the dashboard and the blocker could read it
  differently.
- The setup pages refuse most forms sent by other websites and can't be shown inside them.
- **Updates are signed.** From this version on the blocker itself checks that an update comes from this
  project and is meant for this board, before it is used. Changed files are refused, also if the download page was
  taken over. A version you built yourself, 0.10.0, or an older version can still be installed from a file, after
  a question. This doesn't cover the web installer and USB, ArduinoOTA, or the update from 0.10.0 to this
  version: 0.10.0 can't check signatures.
- **For forks:** `signing/` holds this project's public keys. Remove them with `tools/make_signing_keys.sh --none`: such a
  build accepts any firmware. The release workflow needs your own keys: run the script again without `--none`. If you took over
  this project's `v*` tags, also write your first version with your own keys into `installer/min-update-from`, or the
  workflow stops because the older releases don't know them.
- The dashboard only runs the scripts it was built with, and checks new firmware from the internet
  against its checksum before it is installed.

### Added

- **A second blocker that follows the first.** With two blockers at home, make a key on the first and
  enter it on the second: it then copies rules, paused devices, device names, permanent DNS rewrites,
  profiles and most settings every 5 minutes, encrypted and without a password. It keeps working when the first
  one is gone, and downloads its list and restarts at other times. Not copied: pauses, Wi-Fi, passwords, name
  and address of the blocker, and a list file that you uploaded yourself. While it follows, change these
  things on the first one. Both need this version. Off unless you set it up.
- **A new dashboard.** _Home_ shows how much was blocked today and this week, with charts. _Activity_
  shows every lookup and why it was blocked, and allows a site for an hour or for good. Dark, light or
  like your device, in six colours.
- **Profiles for some devices**, on the _Devices_ page: bedtimes, blocked services, safe search, rules of their own and a pause
  for the devices you choose. They go by the device, not its address, are part of the settings file, and
  go on while ad blocking is paused. They don't work over mobile data or a VPN; the README says what
  else they can't do.
- **Help page** at `/help`, off by default: without the dashboard password, people at home can pause ad blocking for their own device
  for 5 minutes, or ask you to unblock a site. You answer the requests under _Devices_. Profiles, bans and your own block rules
  stay on. The README says what to know before you switch it on.
- **"Is it working?"** checks whether the browser you use really asks the blocker, also while blocking is
  paused. If its lookups go around the blocker, it asks GitHub Pages for six random names.
- **New Wi-Fi setup pages**, dark or light like your phone. They can search again without a
  restart, mark networks that may not work, and say why joining failed, as far as the blocker can
  tell.
- **Forgot the dashboard password?** Hold **BOOT** for 10 seconds and choose a new one in the
  setup. No computer needed; rules, bans and other settings stay.
- **Find out why a site is blocked,** and allow it for an hour or for good: select it under _Activity_.
  Scripts can choose 1 minute to 24 hours. Blocking comes back by itself, also after a restart.
- **Bans follow a device** to a new IP address, and no longer hit the device that gets its old
  one. Your bans carry over. There are exceptions, mostly behind repeaters: see [Device names and
  bans](https://github.com/denzilrdz/esp32-s3-adblock#device-names-and-bans).
- **Devices can have a name and a type:** open one under _Devices_ and select _Name_. Both are
  part of settings exports, and scripts can set them (`POST /api/devices/set`).
- **DNS rewrites that stay:** give a device at home a name for good, such as `nas.home`. They work
  right after a restart, also without internet, and are part of settings exports. The dashboard
  calls them _Redirects_, under _Blocking_.
- **Two stricter blocklists,** built daily next to the default one: Balanced (about 261,000 names)
  and Strong (about 398,000, with malware and phishing sites; it may break a site now and then).
  Choose one under _Blocking → List updates_, [what they
  block](https://github.com/denzilrdz/esp32-s3-adblock#stricter-blocklists).
- **Pause ad blocking with the button on the board:** a short press of **BOOT** pauses it for 5 minutes, another
  one ends the pause. Off by default.
- **A dim light on the board** can show whether the blocker works, is paused or has a problem. Off by
  default; not every board has one.
- **Trackers behind another name are blocked too.** Some sites give a tracker a name of their own that only
  leads to the real one (a CNAME). The blocker now looks where a name leads. Your block rules and the limits of
  a profile count there as well, and an allow rule for the site's name opens it, except for the limits of a profile: only the
  profile's own allow rule does that. This is on after the
  update; the switch is under _Settings → Protection_.
- **Protection against websites that reach into your home** (DNS rebinding), off by default: the blocker can
  refuse public names that point to an address in your network. Plex and Synology's direct QuickConnect work
  with it. A home server with a public name needs an allow rule, and so do some programs that reach themselves
  over a public name, such as Dropbox or MEGA. Sites you allow aren't checked.
- **Devices are recognized by themselves:** one without a name from you shows the name it gives itself and what it
  seems to be, such as a phone, a TV or a printer. Some devices say nothing, and the kind is often a guess. Your own names
  always count more, and nothing but the display goes by a found one. There is also a new kind of device, smart home.
- **Privacy:** _Settings → Privacy_ says what the blocker remembers: everything, no devices, or nothing.
  Scripts can read the lookups (`GET /api/log`) and the counters (`GET /api/history`).
- **Home Assistant and Prometheus:** with a read-only key they can show how much was blocked and
  whether something is wrong (`GET /api/summary`, `GET /metrics`). The key opens nothing else, and there are no devices or names in
  the numbers. Off until you make a key. [How to set it
  up](https://github.com/denzilrdz/esp32-s3-adblock/blob/main/docs/HOME_ASSISTANT.md).

### Changed

- **Holding BOOT for 10 seconds now also removes the dashboard password,** not only the Wi-Fi
  details and a static IP. The setup then asks for a new one and ends with a short press of
  **BOOT**, which keeps somebody nearby from taking over the blocker. You set up the Wi-Fi
  again; a static IP is removed. Until you finish, devices that use the blocker have no internet.
  The read-only key goes too: Home Assistant and similar programs get no more numbers until you make a new one.
  Rules, bans, other settings and the pairing with a second blocker stay. To change only the Wi-Fi, use _Settings → Network → Wi-Fi →
  Change_: it keeps the password, but not a static IP.
- **With several access points of one name, such as a mesh or a repeater, the blocker joins the
  strongest one,** not the first it finds. It chooses at the start and after a lost connection, and stays
  with a connection that works. A repeater without internet can be the strongest one: switch it off, or the
  blocker has no internet either.
- The warning about a weak Wi-Fi signal comes after some minutes below -80 dBm and ends above -75 dBm. Before,
  a single reading below -80 dBm raised it.
- Your Wi-Fi password is refused as the dashboard password in the setup.
- Names under `.lan`, `.internal` and `home.arpa` stay in your network: the blocker answers "no
  such name" itself instead of asking the public DNS servers, unless a DNS rewrite covers them.
  **If your own upstream DNS server knows such names, turn off** _Settings → Technical
  details → Names at home_.
- The dashboard loads faster: it is sent compressed, at about a third of the size.
- A large blocklist upload takes longer over a fast network, about 100 s for 880,000 names,
  because the blocker now keeps answering DNS meanwhile.
- Uploads of lists, firmware and settings are cut off after 5 minutes.
- Refused settings and failed updates say in plain words what is wrong.
- **In the first few minutes after an update the blocker doesn't restart on request.** Such a restart undid
  the update. Settings that need one, _Restart_, _Change Wi-Fi_, a second update and a settings
  file that needs a restart are refused with a message, and nothing is changed; try again a few minutes
  later. A reset with **BOOT** (for up to 10 minutes) and the scheduled restart wait by themselves.
  Cutting the power still undoes the update.
- The blocker's own address (127.x) can't be banned any more. That ban never did anything.
- Going back to 0.10.0 is possible, but it ignores device names, can lose rewrites without an end,
  applies bans to the last known IP address, and it erases the storage if it can't read it at a
  start. Export your settings first. This is also true if an update is undone by itself:
  - Profiles stop working: **children's devices have no limits until you update again.** The profiles
    stay stored.
  - "Allow for an hour", the help page and the choice what is remembered are gone.
  - An uploaded blocklist is replaced at the next daily update.
  - Following another blocker, the checks for disguised trackers and for names that point into your home, the read-only
    key, the pause with **BOOT** and the light don't work. They come back with the next update.
  - **With two blockers, press _Stop following_ on the second one before you take either of them back.** Otherwise the second
    one can later copy what the first one has lost, or replace what you changed on it meanwhile.
  - Holding **BOOT** for 10 seconds then removes neither the dashboard password nor the read-only key.

  Its Wi-Fi setup has the fault described under _Security_, so don't set up the Wi-Fi with it.

For scripts:

- Some errors have other codes:
  - A rule: 409 if the list is full (was 400), and 507 if it can't be saved, memory is short or the saved list
    can't be read.
  - A ban that can't be saved: 507. A rewrite: 507 if the saved ones can't be read; one that only couldn't be saved
    still answers 200 and says so.
  - A settings import: 507 if memory is short, or if nothing of it could be saved.
  - `POST /api/firmware`: 400 for a wrong or damaged file and 507 if it can't be written (was 500).
  - Blocklist: `POST /api/blocklist/settings` 500 if the address or time can't be saved; an upload 500 if the list is
    in use but a restart may replace it. These two and `POST /api/blocklist/update`: 507 if the storage
    can't be read, the settings only for a different address.
  - `GET /api/settings/export`: 507 if a part can't be loaded or memory is short, 409 if a permanent rewrite would loop
    without the others.
  - An upload that takes over 5 minutes: 408, but usually the connection just closes without an answer.
  - Whatever needs a restart: 409 while a new version is still being checked.
- `GET /` always answers compressed: curl needs `--compressed`.
- `/api/why` and `/api/log` say when a profile blocked a name.
- Adding an allow rule answers with what now applies to the name, instead of `ok`.
- `/api/stats` lists devices with a name or ban that haven't asked since the last start (`seen` is
  `false`, `ip` can be empty). Counts per device stay with a device that gets another IP address.
- `/api/stats` has new fields: where the blocklist came from (`blocklist.source`,
  `blocklist.from`), whether one is being downloaded (`blocklist.downloading`), whether custom
  rules are not in use (`rulesState`), whether the storage can be read (`storage`), whether the
  DNS service runs (`dnsRunning`) and how many replies couldn't be sent (`dns.sendFailed`). Also new: a DNS provider that waits to be
  tried again (`retryDue`), each device's name, type and profile (`type`, `profile`, and `key`: whether it goes by hardware or IP
  address), what it says about itself (`found`, `foundType`), saved data that couldn't be read completely (`devicesIncomplete`, `bansIncomplete`, `rewrites.incomplete`), and
  the number of profiles and of open requests from the help page (`family`, `help`), and allow rules with an end
  (`rules.allowUntil`), and the access point (`wifi`: `bssid`, `channel`, `weak`). `/api/config` has `find_names`, `help`, `qlog`,
  `btn_pause`, `led`, `led_pin`, `key` and `key_used`.
- `/api/health` has the new issues `rules_off`, `rules_incomplete`, `profiles_incomplete`, `bans_incomplete`,
  `rewrites_incomplete`, `storage_unreadable`, `dns_down` and `blocklist_on_flash`.
- `POST /api/storage/reset` starts with empty storage if the board can't read it any more.

### Fixed

- The daily blocklists are built from Hagezi's mirrors at GitLab and Codeberg, as those lists can't be reached at GitHub
  since 31 December 2026. If one address fails or has an old copy, the other is used. Boards don't need an update for this.
- If the storage can't be read at a start, nothing on it is erased any more unless you ask for it.
  The board answers DNS without lists and says so, on the dashboard too (`storage_unreadable` in
  `/api/health`). See _Troubleshooting_ in the README. An uploaded blocklist is kept as well: a different
  list address is refused until the storage can be read again.
- A firmware upload that failed at the very end, or had two files, could still start after the next
  restart.
- A `factory-…` image uploaded as an update is refused before anything is written.
- A power cut while other DNS servers were being saved could reset all other settings, and allow
  unencrypted DNS again. Now only the choice of servers is repaired.
- A settings file with only an update time for the blocklist no longer changes its address, and an
  import that could save the settings only in part says so.
- A settings file with letters such as é or ü written as they are (not as `\u00e9`) was read
  wrongly.

**Blocklist**

- An uploaded blocklist stays. Before, the next daily update replaced it. Daily updates are off
  while it is in use; _Update now_ or a different URL goes back to the URL's list.
- A new list URL is downloaded right away instead of at the next daily update. A failed _Update
  now_ is tried again hourly, up to 6 times, and one asked for just before a restart is not
  lost.
- Updates and uploads no longer fail with "not enough flash" after an earlier one went wrong
  (#34). An upload during a running update is refused with a message.
- The previous list is kept until the new one is installed and checked, and a read error on
  flash is no longer taken for a damaged list. If an install fails while the list is read
  straight from flash, whichever valid list is left goes on blocking (idea from #37).
- A very large list (from about 550,000 names) that has to be read from flash after an update is no
  longer reported as "No blocklist loaded". It blocks, only slower, and the dashboard offers the restart
  that loads it into memory. In `/api/health` this is `blocklist_on_flash` instead of `blocklist_empty`.
- A list URL or update time that can't be saved is reported, also by a settings import.
- Going back to the default blocklist is only reported as saved once it is.
- The daily default list no longer shrinks when one of its sources is suddenly almost empty: the last
  good one stays online.

**Custom rules, bans and rewrites**

- "Saved" now means saved. If flash is full or failing, the dashboard says so and nothing
  changes (a rewrite works until the next restart, and the board keeps trying to save it). A
  power cut during a save can no longer empty a list.
- A list that can't be read completely is never overwritten by an edit or left out of an export
  without a word. The page _Blocking_ says so.
- If the saved bans or rewrites can't be read completely, `/api/health` says so (`bans_incomplete`,
  `rewrites_incomplete`), for bans also `/api/stats` (`bansIncomplete`). A banned device can be online
  again then, and nothing said so. Those that could be read still apply, and `POST /api/bans/reset`
  starts again with them. Lines that make no sense count too, and `/api/why` has the same
  `bansIncomplete`.
- While bans are missing, one whose device isn't known any more stays at its IP address and can't move
  on with the wrong device. Look through your bans after such damage.
- Starting again with the bans or names that could be read uses the better of two reads. After a start
  with too little memory it could empty the list.
- Many long rules no longer use up the memory that Wi-Fi needs, which could stop the board from
  starting. If memory is short, a change, import or export is refused with that reason, and
  nothing is lost.
- If a start fails before Wi-Fi is up, the board starts once more without your custom rules. They
  stay stored, and the dashboard has a button that loads them again.
- If the stored rewrites can't be read, a settings file is still exported, without them, and says
  so. To make them editable again, import a settings file that has rewrites, or start again with
  those that could be read (`POST /api/rewrites/reset`). Both lose what could not be read, rewrites
  with an end included.
- A settings import names each part that could not be saved. "List full" and "invalid domain" are
  separate messages.

**DNS and Wi-Fi**

- Uploading or downloading a large blocklist or new firmware, or importing many rules, no longer
  delays DNS answers by seconds or restarts the board.
- Lookups survive a dropped connection to the DNS provider: waiting queries go to another one at
  once, and a provider that is only slow is no longer given up as down. One that has really
  stopped answering is noticed, so the plain-DNS fallback can take over if you allowed it.
- A burst of queries can no longer hold up answers that are already on their way.
- Fewer lookups get lost when a device asks for many names at once, as a browser does for a web page. A lost
  one held up the page for 1 to 5 s.
- `http://s3adblock.local` opens at once on a Mac. Some programs waited 5 s each time, because the
  board didn't say that it has no IPv6 address.
- While the internet is down, a lookup fails after a few seconds. Lookups that had to wait their turn
  took up to 14 s, longer than devices wait for an answer.
- The board gets back on its feet by itself when the router loses its address, when Wi-Fi drops
  during a blocklist download, or when the DNS service can't start at first. The dashboard stays
  reachable in the last case.
- The dashboard's uptime no longer starts again from zero after 49.7 days.
- A scheduled restart also waits for a list upload or a settings import, not only for firmware.

### Documentation

- First steps for beginners, and new sections on privacy, what to do when the internet stops, a
  forgotten password, and how to stop using the blocker.
- Router guide: check the blocker's address before changing DNS, reconnect devices afterwards,
  and use a static IP if the router has no reservations.
- The README starts with what the blocker does for people and what it can't do. Its comparison with
  other projects was read again. The web installer looks like the dashboard.
- The web installer says that installing again always removes the password, Wi-Fi details and
  settings. The supported list size is corrected to 900,000 domains.
- Issue forms for questions and for sites blocked by mistake.

## [0.10.0] - 2026-12-26

Setup no longer needs the serial console, and the board can have a static IP. Update from
the dashboard (_Device → Check for updates_); settings and the password are kept, and the
board stays on DHCP until you change it.

### Added

- Choose the dashboard password on the Wi-Fi setup page, right after the Wi-Fi password: no
  more fetching a one-time code from the serial console (#28). The code remains for boards
  whose Wi-Fi comes from `secrets.h`. Boards that already have a password are unaffected.
- Static IP (_Settings → IP address_) for routers without address reservations (#28). A new
  address is on trial: log in at it within 10 minutes, or the board returns to DHCP, as it
  does after a restart. Addresses in use by another device are refused. Not part of settings
  exports.
- Hold **BOOT** for 10 seconds while the board is running, then let go, to clear the Wi-Fi
  details and static IP. The documented "hold BOOT while powering on" starts the chip's
  flashing mode instead.

### Changed

- Poll dashboard statistics every ten seconds while visible and every minute in background
  tabs, and avoid overlapping refreshes. Visible upstream tests refresh every second.
- Build dashboard JSON directly into a growing buffer, avoiding temporary strings and
  rejecting incomplete responses if memory runs out.
- Use a smaller dashboard response for live statistics, refreshing rules and other
  settings on demand and once a minute. Keep the full stats API for existing clients,
  and expose a settings-only endpoint for consumers that do not need live counters.
- Use compact 16-bit DNS cache links, saving 192 KiB of PSRAM at the default capacity
  without reducing space for cached responses.
- Reuse domain and parent-domain hashes across the custom rules and main blocklist,
  preserving allowlist precedence.
- Carry the DNS cache key hash with each pending upstream query so inserting its
  authenticated answer does not hash the question again.
- Compare cached questions directly in the first payload block when possible and
  avoid relinking the most recently used entry on repeated hits.

### Fixed

- Keep unsaved dashboard settings when a session expires and the user logs in again.

## [0.9.0] - 2026-12-24

Each blocker can have its own name, so several can run on one network. Update from the
dashboard (_Device → Check for updates_); settings are kept, and the name stays
`s3adblock` until you change it.

### Added

- Configurable device hostname in Settings, allowing multiple blockers on the same LAN.
  The name persists across restarts and updates, and is not copied during backup import.

### Fixed

- The 2026-12-17 daily blocklist wasn't published: its Pages deploy looked for the
  site artifact before the run listed it. Pages deploys now wait until it is listed.
  A manual Pages redeploy (`gh workflow run pages.yml`) failed every time; it works
  again.

## [0.8.2] - 2026-12-08

The default blocklist moved to GitHub Pages: the old download stopped updating on
2026-12-07, so boards on the default list kept blocking with a list that no longer
changed. Update from the dashboard (_Device → Check for updates_); settings are kept,
and the board fetches the new list at its next daily update.

### Fixed

- The daily default blocklist stopped updating on 2026-12-07: the repository's
  releases became immutable, so its release asset can't be replaced. It is now
  published on the project's GitHub Pages site
  (`https://denzilrdz.github.io/esp32-s3-adblock/blocklist.bin`), the new default
  Blocklist URL. Boards using the default (including the old release URL) switch to it
  with this firmware; a custom Blocklist URL is kept as it is.

### Security

- The project earned the OpenSSF Best Practices passing badge (README, `SECURITY.md`).

## [0.8.1] - 2026-12-07

Security hardening of the project around the firmware: fuzzing, CodeQL, OpenSSF
Scorecard and signed release files. The firmware behaves the same as 0.8.0. Update
from the dashboard (_Device → Check for updates_); settings are kept.

### Security

- Fuzzing: libFuzzer targets (ASan + UBSan) for every parser of untrusted input in
  `lib/core` (DNS queries and answers, DoT/DoH framing, blocklist, settings and rule
  files), run weekly and on pull requests (`tools/fuzz.sh`, `fuzz/`).
- OpenSSF Scorecard runs weekly; its badge is in the README.
- CodeQL scans C/C++, Python, JavaScript and the workflows on every push and pull
  request (`codeql.yml`).
- `tools/setup-dev.sh` needs uv: the unpinned `pip` fallback is gone, so developer
  tools are always installed from `uv.lock` with hash checks.
- Releases now carry the signed build-provenance bundle
  (`firmware-esp32s3-vX.Y.Z.intoto.jsonl`) and are published as immutable releases.
- CodeQL findings fixed: the IPv6 text formatter in DNS rewrites checks every
  `snprintf` (it could not overflow, but nothing proved it), and the dashboard tools
  find inline scripts with an HTML parser instead of a regex.
- `SECURITY.md` brought up to date (session login, the public `/api/health`,
  certificate date checks) and now says how the code is checked.

## [0.8.0] - 2026-11-23

Faster lookups after quiet periods, and a much more detailed health check for
monitoring. Update from the dashboard (_Device → Check for updates_); settings are
kept.

### Added

- `GET /api/health` reports more, all additive (existing fields and issue codes are
  unchanged): DNS totals since boot (queries, blocked, forwarded, cached, SERVFAIL,
  discarded, rate-limited), the average answer time and upstream time over the last
  5 minutes, cache size, free heap and PSRAM, sockets in use, flash use, chip
  temperature, Wi-Fi reconnects, hours to the next blocklist update and the last
  update result as a code, boot and crash counts (kept across restarts), liveness,
  OTA state and the git commit of the build. New issue codes: `dns_slow`,
  `socket_pressure`, `queries_dropped`, `fs_low`, `temp_high`, `task_stalled`,
  `ota_rolled_back`.

### Fixed

- Cache misses after a quiet spell no longer take ~2 s. Cloudflare's TLS session
  tickets expire 5 minutes after the full handshake, so when the board reconnected
  later (for example when a cached name expired), it had to do a full TLS handshake
  (~1.5 s on this chip) while the query waited. The board now renews the session in
  the background shortly before the ticket expires, while no query is waiting, so
  reconnects resume in about 0.1 s.

## [0.7.0] - 2026-11-23

A health check for monitoring: point an uptime monitor at `/api/health` to be told
when the blocklist goes stale, DNS falls back to unencrypted, or the board crashed,
without giving it the dashboard password. Update from the dashboard (_Device → Check
for updates_); settings are kept.

### Added

- `GET /api/health`: a password-free health check for uptime monitors. It returns
  an overall `ok`, short issue codes (`blocklist_stale`, `plain_fallback`,
  `upstream_down`, `crashed`, …) and a few harmless status values (version, uptime,
  blocklist size and age, heap, Wi-Fi signal), never clients, names or settings. See
  _Health check for monitoring_ in the README.

## [0.6.1] - 2026-11-13

Security fix: the board stops trusting a certificate authority whose keys were
compromised. Update from the dashboard (_Device → Check for updates_); settings are
kept.

### Security

- The board no longer trusts the `emSign ECC Root CA - G3` certificate authority:
  eight of its intermediate certificates had their private keys stolen
  ([GHSA-6q48-6c7w-9gw2](https://github.com/advisories/GHSA-6q48-6c7w-9gw2)), so
  someone holding one could have impersonated Cloudflare, Quad9 or GitHub to the
  board on a path they control. The board removes it from its built-in certificate
  list at startup (the other emSign roots are unaffected and stay).
- Development tools: patched `certifi`, `filelock` and `virtualenv` (Dependabot
  alerts; nothing in the firmware).

## [0.6.0] - 2026-11-13

Fixes from a full security and robustness audit, all tested on a board: no device on
the network can restart the board, stall DNS or push it onto unencrypted DNS any more,
and firmware updates from the dashboard are checked before they are kept. Update from
the dashboard (_Device → Check for updates_); settings are kept.

### Added

- A dashboard demo on the installer site
  ([denzilrdz.github.io/esp32-s3-adblock/demo/](https://denzilrdz.github.io/esp32-s3-adblock/demo/)):
  the real dashboard with a simulated board behind it, so anyone can click around
  before buying one. Traffic follows a household day (quiet nights, busy evenings,
  bursts when an app opens); pausing, rules, rewrites, bans, upstream tests and
  reboots all respond. Nothing leaves the browser.

### Fixed

- A burst of lookups for a slow website (many names whose own DNS servers take more
  than 2.5 s) could mark every encrypted upstream down one after another and switch
  the whole network to plain, unencrypted DNS for up to 5 minutes. Such a burst now
  counts as one failure, an upstream that is still answering other lookups is never
  marked down, and while every encrypted upstream is down they are retried every
  10 s so plain DNS ends quickly.
- Any device on the network could restart the board by asking a DNS question over
  TCP and then reading the answer a few bytes at a time. Each TCP answer now has to
  go out within 1 second, or the connection is closed.
- One device sending lots of lookups for names that aren't cached could use up all
  32 waiting slots, so every other device got errors. When the slots run short, one
  device is now held to half of them, keeping room for everyone else.
- A flood of DNS queries from one device could starve the board's other work until
  it restarted itself; the DNS task now pauses briefly between batches.
- Banning a client or importing settings paused every DNS lookup on the network
  while the ban list was written to flash; adding a DNS rewrite paused them while
  a log line was printed. Both now happen without holding up lookups.
- The _Clients_ list stopped adding devices after the first 96 it had seen (phones
  with private Wi-Fi addresses get new ones over time) until the board restarted.
  The device not seen for longest now makes room.
- Any device on the network could fill the board's memory without logging in by
  sending one huge (or endless) web request. Requests to the dashboard larger than
  8 KB, other than file uploads, are now refused straight away.
- Someone holding a dashboard session could guess the current password without
  limit on the password-change form; it now has the same lockout and delay as the
  login.
- A blocklist URL longer than 199 characters was accepted, then lost at the next
  restart, and made settings exports that couldn't be imported. It is now refused
  with a clear message, and changing the URL forgets the old list's download tag.
- The upload endpoints could answer a later request using an earlier upload's
  login check. Each request is now checked on its own.
- A file upload from someone who isn't logged in was still read to the end (as
  slowly as the sender liked), keeping the dashboard busy. It is now refused at
  once.

- A firmware update that got stuck while starting up (for example unable to join
  Wi-Fi) left the network without DNS until someone unplugged the board. It now
  rolls back to the previous firmware after 10 minutes. An update is also only kept
  once the dashboard answers, so a broken dashboard can't block the next update.
- A browser opening several connections to the dashboard could use up the board's
  network sockets and make encrypted DNS reconnects or the blocklist download fail.

- A blocklist of close to 1 million names installed once and then every later update
  failed with "not enough flash" (two copies of it don't fit). The limit is now
  900,000 names, which leaves room for the update's copy. A bigger list already on
  the board keeps working, but its updates are refused: pick a smaller list.
- The daily default blocklist no longer lets its source lists block the board's
  update site, GitHub, its DNS and time servers or big shared hosting (they are
  dropped with a warning), nor whole suffixes like `co.uk`. A list that shrinks to
  less than half or grows to more than double is not published.

- Replies now repeat the question exactly as it was asked (upper/lower case
  included). A router or resolver that forwards to the board and randomises letter
  case as an anti-spoofing measure (DNS 0x20) rejected every answer before.

- A DNS answer larger than 4 KB made the client wait 2.5 s for an error and counted
  against a healthy upstream (over DNS-over-HTTPS it also dropped the connection).
  Such a lookup now fails at once and nothing is marked down.

### Security

- Encrypted DNS connections now refuse an expired or not-yet-valid server
  certificate once the board's clock is set (the TLS library never checked dates).
- Plain (unencrypted) fallback DNS now uses a random source port that changes after
  every burst of lookups, which makes forged answers much harder to slip in.
- One device asking with DNSSEC checking disabled (`dig +cd`) could make the cache
  hand an unvalidated answer to every other device. Such answers are no longer
  cached.

- The one-time setup code shown on the serial console at first boot is now made
  from the hardware random number generator with its entropy source switched on
  (Wi-Fi isn't running yet at that point).

- The dashboard's Content-Security-Policy also sets `base-uri 'none'`,
  `form-action 'self'` and `object-src 'none'`.

## [0.5.0] - 2026-11-11

Adds a one-click test of every upstream DNS server. Update from the dashboard
(_Device → Check for updates_); settings are kept.

### Added

- _Test all upstreams_ under Upstream DNS on the dashboard: looks up `example.com`
  once through every upstream (Cloudflare and Quad9 DNS-over-TLS, DNS-over-HTTPS and
  plain DNS, standby ones included) and shows the result and latency of each, or why
  it failed (e.g. the TLS error code). Normal lookups keep working during the test.

### Fixed

- A standby upstream (e.g. Quad9) no longer shows "down" for days after a short
  outage. It stayed that way because standbys are only used when the active upstream
  fails; a passing test now puts it back to standby.

## [0.4.4] - 2026-11-09

Makes the board's reconnect after a router reboot more reliable with slow routers.
Update from the dashboard (_Device → Check for updates_); settings are kept.

### Fixed

- A slow router no longer cuts off the board's own reconnect. A TP-Link Deco that is
  still starting took up to 25 s to hand out an address; the board now waits up to
  30 s for it instead of restarting the join. At boot every join attempt gets 30 s
  (it was 15 s after the first).

## [0.4.3] - 2026-11-09

Fixes the board staying offline for up to 10 minutes after a router reboot. Update
from the dashboard (_Device → Check for updates_); settings are kept.

### Fixed

- After a router reboot the board could stay offline for 10 minutes, until it
  restarted itself, even though the Wi-Fi was back: while a mesh router (e.g. TP-Link
  Deco) starts up it reports a reason the Wi-Fi driver doesn't retry. The board now
  retries on its own (10 s after the drop, 20 s later, then every 30 s) and rejoins
  within about 30 s of the router being ready. Devices using it for DNS no longer show
  "no internet" for those minutes.

### Changed

- The log names the reason for each Wi-Fi drop. With _Settings → Log level → debug_ it
  also shows every disconnect and which mesh node and channel the board joins.

## [0.4.2] - 2026-11-08

Fixes a false spike in the dashboard's queries-per-minute chart. Update from the
dashboard (_Device → Check for updates_); settings are kept.

### Fixed

- The _Queries per minute_ chart no longer shows a false spike (e.g. 1,800/min) right
  after logging in, pressing a button or a reboot. Two samples taken a moment apart
  turned a few queries into a huge per-minute rate; rates now need at least 10 s of
  history.

## [0.4.1] - 2026-11-08

Fixes a restart loop while the router reboots. Update from the dashboard (_Device →
Check for updates_); settings are kept.

### Fixed

- A board that has joined its Wi-Fi before no longer ends up restarting over and over
  while the router comes back from a reboot. Mesh routers (e.g. TP-Link Deco) can show
  their network before they let devices in, and the failed joins looked like a wrong
  password, so the board opened its setup network and restarted every few minutes. It
  now keeps retrying a known network (every 5 s, slowing to every 30 s) and never
  opens the setup network on its own. To enter a new Wi-Fi password, hold **BOOT**
  while powering on or use _Forget Wi-Fi_ in the dashboard.

### Changed

- The link-preview card (installer site and GitHub) also lists backup and restore.

## [0.4.0] - 2026-11-07

Settings backup and restore, an optional scheduled reboot, and dropdowns instead of
typing in the dashboard. Update from the dashboard (_Device → Check for updates_);
settings, bans and rules are kept, and going back to an older version is safe (it
ignores the new reboot settings).

### Added

- **Settings backup and restore** (_Device → Backup & restore_): export the settings,
  reboot schedule, blocklist URL and update time, custom block/allow rules and banned
  clients to one JSON file, and import it on the same or another board. The whole file
  is validated first and a bad one changes nothing (the error names the field);
  sections missing from a file are left as they are. Passwords, Wi-Fi and rewrites are
  never exported. Scriptable: `GET /api/settings/export`, `POST /api/settings/import`.
- **Scheduled reboot** (_Settings → Time & scheduled reboot_): never (default), every
  day, or once a week, at a time in the device's time zone. The dashboard shows the
  next one; it waits for the clock, never runs twice in a day (DST included), skips a
  day right after a start, and waits while firmware is being installed. The reason
  shows under _Last restart_.

### Changed

- **Dropdowns instead of typing**: time zone (50 common zones with daylight saving
  rules, a _Use this browser's time zone_ shortcut, or a custom POSIX string),
  blocklist update time and reboot time (hour and minute), blocked-answer TTL, and
  readable upstream and log-level names.
- The blocklist update time is checked strictly (`HH:MM`); `2:5x` used to be read as
  02:05.
- README: a Settings screenshot, a tidier Rewrites one (no longer cut off mid-row), and
  sections on backup and scheduled reboot. New images are palette-compressed (~70%
  smaller).

## [0.3.0] - 2026-11-06

Temporary DNS rewrites: point any name at your own IP address or another domain for
15 minutes to 24 hours from the new _Rewrites_ tab. Update from the dashboard
(_Device → Check for updates_); settings, bans and rules are kept, and going back to an
older version is safe (it ignores the saved rewrites).

### Added

- **Temporary DNS rewrites** (new _Rewrites_ tab): answer a domain with your own IPv4
  or IPv6 address, or point it at another domain (CNAME), for 15 minutes to 24 hours,
  picked from a dropdown. `*.example.com` covers every subdomain; an exact name wins
  over a wildcard. Rewrites beat the block and allow lists, keep working while blocking
  is paused, survive a reboot (they resume once the clock is set) and end by
  themselves. Answers use a TTL of at most 30 s, so devices let go of them quickly.
  Also scriptable: `POST /api/rewrites/add` (`d`, `t`, `m` minutes) and
  `/api/rewrites/remove`.

### Changed

- The dashboard screenshots and the link-preview card show the new _Rewrites_ tab, and
  the images are about 70% smaller.

- The installer page says what the blocker does and shows a proper preview card when
  its link is shared; the README shows the dashboard.
- The IPv6 warning in the README and router guide says that IPv4 alone is enough on
  a home network.

## [0.2.8] - 2026-10-23

Every possible hang now ends in a restart with its reason, and failed blocklist
downloads explain themselves. Update from the dashboard (_Device → Check for updates_);
settings and bans are kept.

### Fixed

- No hang goes unnoticed: whatever the 5 s hardware watchdog can't see (the dashboard,
  the blocklist download, the encrypted-DNS task) now has a software watchdog, so a
  real hang still restarts the board, with the reason shown under _Device → Health_
  ("web task stuck", "blocklist download stuck", ...). Slow internet or a slow phone
  never counts as a hang.
- A device reading the dashboard page extremely slowly can no longer keep the
  dashboard busy for everyone else (the page send is cut off after 20 s).
- A watchdog crash names the tasks that didn't respond (for example "crash (task
  watchdog): dns_up (CPU 1)") instead of a cut-off message.

### Changed

- A failed blocklist download says where and why under _Blocklist_, for example
  "network error: connect failed (hop 2 open: ESP_ERR_HTTP_CONNECT, errno 113, 20.1 s)"
  (hop 1 is the list URL, hop 2 GitHub's download server), instead of only "connect
  failed".

## [0.2.7] - 2026-10-23

Fixes the board restarting on its own, and the dashboard now explains restarts.
Update from the dashboard (_Device → Check for updates_); settings and bans are kept.

### Added

- _Device → Health_ shows why the board last restarted: power on, a power dip, a crash
  or watchdog, or the firmware's own reason (for example "Wi-Fi down for 10 min",
  "firmware update" or the Reboot button). After a crash it also shows the crash
  record (the task, the reason and a backtrace for decoding), even one from before
  this update, so a restart can be explained without a USB cable.

### Fixed

- The board could restart on its own (a watchdog reset) when a phone or laptop sent a
  dashboard request slowly, for example when its Wi-Fi hiccuped mid-request: the web
  server busy-waited and starved the system for more than 5 s. One slow device on the
  network was enough, without a password. The dashboard now runs at the lowest
  priority and can't reset the board.
- The daily blocklist download could also restart the board when connecting to
  GitHub took more than 5 s (a slow DNS lookup, connection or handshake around 03:00).
- A slow encrypted handshake with the DNS provider no longer risks a watchdog reset.
- A DNS-over-TLS answer larger than 4 KB is skipped instead of closing the encrypted
  connection and failing every other lookup on it.

## [0.2.6] - 2026-10-23

The dashboard now asks for a password before showing anything. Update from the
dashboard (_Device → Check for updates_); settings and bans are kept. After the
update, reload the dashboard tab once to get the login screen.

### Security

- The dashboard now opens on a login screen. Before, anyone on your network could see
  the statistics, connected devices and settings without a password (only changes
  needed one). You stay logged in while the page is open (up to 24 h, or 30 min after
  closing it), there is a _Log out_ button, and changing the password logs out every
  browser. Scripts can keep using Basic Auth.

## [0.2.5] - 2026-10-22

A DNS reliability fix for router restarts and internet drops. Update from the
dashboard (_Device → Check for updates_); settings and bans are kept.

### Fixed

- DNS could stay slow or stop answering after a router restart and internet drop until
  the board was restarted. The internet is slow for a while after it comes back, and
  every slow answer counted as a failure, so working DNS providers were marked down
  one after another and the board could open an encrypted connection to each of them,
  enough to run out of memory. It now keeps at most two encrypted connections open,
  and a provider that is still answering is no longer marked down for being slow.
- The dashboard's _Free heap_ line also shows the largest free memory block, and a
  failed encrypted connection is logged with its error code.

## [0.2.4] - 2026-10-21

A Wi-Fi reliability fix. Update from the dashboard (_Device → Check for updates_);
settings and bans are kept.

### Changed

- A board that has joined its Wi-Fi before no longer opens the setup network when that
  network is missing at boot (e.g. the router is still starting after a power cut). It
  retries every 5 seconds until the network is back. The setup network still opens for
  new or mistyped credentials, and for a known network that keeps rejecting the
  password.

## [0.2.3] - 2026-10-18

A Wi-Fi setup fix. Update from the dashboard (_Device → Check for updates_);
settings and bans are kept.

### Fixed

- After a failed Wi-Fi join (e.g. a wrong password) the setup page showed no networks,
  only "Other network", so the name had to be typed by hand: the scan ran while the
  board was still retrying the saved network. It now stops that first, so the list is
  always filled, and the page offers "Re-enter the password for `<network>`" in one tap.

## [0.2.2] - 2026-10-18

Fixes for bans and for Wi-Fi setup. Update from the dashboard (_Device → Check for
updates_); settings and bans are kept.

### Fixed

- A banned device could be silently unbanned: after a restart, changing any ban
  rewrote the list from the devices seen since boot, dropping banned devices that were
  offline. The ban list is now kept on its own and only changes when you ban or unban.
- A ban didn't apply once the board had seen 96 devices (the client table was full),
  and banning a device that wasn't in the table answered "unbanned". Bans now apply
  regardless, and a full ban list (32) says so.
- The dashboard's client table no longer reorders itself while you use it (it was
  sorted by activity and redrawn every few seconds, so a Ban click could land on the
  wrong device). Clients are listed by IP.
- Wi-Fi setup could save a secured network without its password: the board then
  couldn't join, fell back to setup mode and stopped answering DNS. Setup is now two
  steps: tap a network, then a page with its name filled in asks for the password
  (required for secured networks, 8 to 63 characters), and the board checks it before
  saving. If a saved network doesn't join, the setup page says which one failed.

## [0.2.1] - 2026-10-18

Two fixes found testing v0.2.0 on hardware. Update from the dashboard (it offers the
update when it opens); settings are kept.

### Fixed

- Wi-Fi setup page: a hidden network typed under _Other network_ could be saved as the
  first listed network, which was preselected. Nothing is preselected now, and typing a
  name selects _Other network_.
- Dashboard chart: on a short time span the x-axis could show the same time twice. Ticks
  now fall on round times (every 5 s, 1 min, 5 min, ...).

### Changed

- The Wi-Fi setup page's scan buffers are allocated only in setup mode, giving back
  about 2 KB of RAM in normal operation.

## [0.2.0] - 2026-10-18

A redesigned dashboard with live charts, a friendlier Wi-Fi setup page and a new web
installer. Update from the dashboard (_Device → Check for updates_ on older versions);
settings are kept. From this version the dashboard checks for updates by itself.

### Changed

- Redesigned dashboard: a block-rate headline, stat tiles with trend lines, a live
  queries-per-minute chart (allowed vs blocked, with hover details), a breakdown of how
  queries were answered, upstream health with latency trends, per-client bars and a
  client filter, removable rule chips, health meters, a section menu and light/dark
  themes (follows the system, or pick one). The charts use what the page has seen since
  it opened; nothing new runs on the board.
- The dashboard checks for firmware updates when it opens and shows a banner when one
  is available (no more _Check for updates_ click).
- Wi-Fi setup page: tap a network from a list with signal strength and lock icons
  (duplicates and hidden networks removed, strongest first), _Other network_ for hidden
  ones, show-password toggle, clearer saved and error pages; works without JavaScript.
- Web installer: new layout with numbered steps, troubleshooting, the current version
  and a browser-support message; the GitHub Pages site gets a 404 page.

## [0.1.5] - 2026-10-18

Faster recovery after an internet outage, and a daily blocklist. Update from the
dashboard (_Device → Check for updates_); settings are kept.

### Fixed

- After an internet outage (e.g. ISP maintenance) lookups could keep failing for up to
  5 minutes once the connection was back, because every provider had backed off. When
  every upstream fails at once the board now retries every 10 s, recovers within
  seconds, and resets the other upstreams to "unknown" instead of leaving a stale
  "down" on the dashboard (plain DNS too, once encrypted DNS is back).

### Changed

- The default blocklist is now rebuilt daily (was weekly). If nothing changed, the
  file isn't re-uploaded, so boards skip the download.
- The default time zone is now `UTC0` (was a fixed regional zone), so the daily
  update runs at 02:00 UTC until you set yours under _Settings → Time zone_ (POSIX TZ
  string; the field shows examples). Boards that already saved settings keep their
  zone.
- README rewritten: highlights, a comparison with Pi-hole and the C3 original, a
  contents list and a flow diagram.

## [0.1.4] - 2026-10-17

The dashboard now reports the result of an update. You see it on updates made
_from_ v0.1.4 onward: updating a v0.1.3 board still ends at "installed, rebooting..."
(reload the page after a few seconds).

### Fixed

- After _Download & flash_ the dashboard stayed on "installed, rebooting...". It now waits
  for the device to come back and shows the version it runs (or that the update rolled
  back, or to reload the page if the device takes longer than 3 minutes).

## [0.1.3] - 2026-10-17

Update from the dashboard (_Device → Check for updates_) on v0.1.2. From this release
on, the update check knows when a future release can't be installed over the air.

### Added

- The dashboard update check refuses releases it can't install safely: a release that
  needs a USB flash from the running version (`minUpdateFrom` in `update.json`, set from
  `installer/min-update-from`), or an `update.json` format it doesn't know (`schema`).
  It shows why, with a link to the release notes. Boards can still skip versions.

## [0.1.2] - 2026-10-17

From this release on, the dashboard can update the board itself (_Device → Check for
updates_). Boards on v0.1.1 or older don't have the button: update them once from the
dashboard with `firmware-esp32s3-v0.1.2.bin` (v0.1.1) or over USB (v0.1.0).

### Added

- Dashboard _Device → Check for updates_: compares the running version with the latest
  release and, with **Download & flash**, downloads the firmware into the browser from
  GitHub Pages and installs it through the normal upload (same password, health check
  and rollback). Releases now also publish `firmware-esp32s3.bin` and `update.json` to
  Pages. The dashboard's Content-Security-Policy allows fetches to that site only.
  Build-time `UPDATE_BASE_URL` points forks at their own Pages site.

## [0.1.1] - 2026-10-15

Bug fixes from testing v0.1.0 on the board (dashboard updates, rollback, upstream
failover with a blackholed or impersonated server, plain-DNS fallback on and off).

**Upgrading from v0.1.0:** v0.1.0 can't install updates from its dashboard (first fix
below), so flash this release once over USB:

- from source with PlatformIO (`pio run -e esp32s3 -t upload`): settings, Wi-Fi and
  the dashboard password are kept;
- or with the [web installer](https://denzilrdz.github.io/esp32-s3-adblock/): its
  image covers the settings area, so you set up Wi-Fi and the dashboard password again
  (the downloaded blocklist is kept).

From v0.1.1 on, updates from the dashboard work and keep everything.

### Fixed

- Firmware updates from the dashboard crashed the board mid-upload (task watchdog in
  the web task) and never installed; the old firmware kept running. Uploads of
  firmware and blocklists now keep the watchdog fed. Verified on hardware, including
  the automatic rollback of an unhealthy update.
- Boot no longer logs dozens of `task_wdt: esp_task_wdt_reset: task not found` errors
  (ESP-IDF 5 reports watchdog feeds from tasks that aren't subscribed).
- When the primary upstream stopped answering (blocked port or dead address), the
  board restarted every ~18 s (task watchdog) and DNS stopped working. It now marks
  that upstream down and keeps answering through the next one.
- Failover from an unreachable upstream is fast: the TCP connect stage is capped at
  1 s, and an upstream is no longer marked down for a query that reached it too late
  to answer (this had taken the healthy Quad9 down too, for ~30 s of SERVFAIL).
- Settings pasted with spaces around them (e.g. a custom DoT IP) are accepted.
- A failed DNS-over-HTTPS connection no longer triggers a burst of reconnect attempts
  (one per queued query); queued queries move to the next upstream.
- After a restart, the dashboard showed the last successful blocklist update as failed
  (its OK flag wasn't saved with the result).

## [0.1.0] - 2026-10-15

First release of the ESP32-S3 fork of
[M-Abozaid/esp32-c3-adblock](https://github.com/M-Abozaid/esp32-c3-adblock).
Tested on an ESP32-S3-DevKitC-1 (WROOM-1-N16R8): Wi-Fi setup, DNS-over-TLS, the
blocklist download and blocking, the response cache, DNS over TCP and the dashboard
password setup.

### Added

- Built on Arduino-ESP32 3.3.12 / ESP-IDF 5.5.5 (mbedTLS 3.6) through the pioarduino
  PlatformIO platform, pinned to release 55.03.312-1 (ESP-IDF 4.4, used upstream, no
  longer gets security fixes).
- ESP32-S3 N16R8 target (`esp32s3`): octal PSRAM, 16 MB flash with two 4 MB OTA
  slots, ~7.9 MB LittleFS and a core-dump partition.
- Encrypted upstream DNS: DNS-over-TLS to Cloudflare and Quad9 by hard-coded IP with
  certificate verification, TLS session resumption, DNS-over-HTTPS fallback, and
  plain DNS only when every encrypted upstream is down (configurable, logged).
- Health-tracked fallback chain with backoff, hedging after 1.2 s and SERVFAIL at
  2.5 s; pipelined DoT; EDNS padding; DNSSEC AD-flag pass-through.
- PSRAM response cache (TTL-aware, LRU, negative caching).
- Blocklist format v2: 48-bit hashes in a bucketed index held in PSRAM, custom
  block and allow rules, parent-domain matching.
- Daily blocklist update at 02:00 local time with ETag, streaming validation, atomic swap
  and boot recovery; retries hourly on failure.
- Dedicated FreeRTOS tasks for UDP/53, TCP/53, upstream, web and maintenance, all on
  the task watchdog; app rollback for unhealthy OTA firmware.
- Local answers for localhost, private reverse zones, `.local` and the Firefox DoH
  canary; optional iCloud Private Relay opt-out.
- Settings in NVS, editable on a new dashboard; hashed dashboard password with a
  serial-console setup code, login lockout, Host/Origin checks, POST-only API.
- Browser installer for the ESP32-S3 (GitHub Pages), release workflow, native unit tests with
  sanitizers and coverage, clang-format/clang-tidy, uv-managed tooling, git hooks.
- Documentation: architecture, router/IPv6 setup guide, Claude Code skills.

### Changed

- Blocking replies: AAAA returns `::`, HTTPS/SVCB return NODATA with an SOA, and
  EDNS clients get Extended DNS Error 15.
- Blocklist builder writes format v2 only; `www.` is no longer stripped.

### Fixed (compared with upstream)

- A failed or corrupt blocklist download no longer leaves the device without a list.
- Large blocklists no longer miss entries in crowded index buckets.
- A slow upstream no longer stalls every other query, the dashboard and OTA.
- Blocklist downloads verify HTTPS certificates and refuse redirects to plain HTTP,
  and follow GitHub's long (~900-character) release-asset redirect.

### Security

- GitHub Actions hardening: workflows audited with zizmor (auditor persona) and
  actionlint in CI and pre-commit; checkout credentials not persisted; per-job
  least-privilege permissions; job timeouts; no template expansion in scripts;
  release builds never use caches; Sigstore build-provenance attestations for
  release binaries; Dependabot cooldown; CODEOWNERS for CI and security-relevant
  paths.

### Removed

- ESP32-C3 and classic ESP32 support (this fork is ESP32-S3 only: PSRAM and 16 MB
  flash are required), upstream's 40-bit blocklist format, the Japanese README,
  the C3 web-installer binaries and the C3 SuperMini enclosure.

[Unreleased]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v1.1.0...HEAD
[1.1.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v1.0.0...v1.1.0
[1.0.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.10.0...v1.0.0
[0.10.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.9.0...v0.10.0
[0.9.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.8.2...v0.9.0
[0.8.2]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.8.1...v0.8.2
[0.8.1]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.8.0...v0.8.1
[0.8.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.7.0...v0.8.0
[0.7.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.6.1...v0.7.0
[0.6.1]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.6.0...v0.6.1
[0.6.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.4.4...v0.5.0
[0.4.4]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.4.3...v0.4.4
[0.4.3]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.4.2...v0.4.3
[0.4.2]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.4.1...v0.4.2
[0.4.1]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.4.0...v0.4.1
[0.4.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.8...v0.3.0
[0.2.8]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.7...v0.2.8
[0.2.7]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.6...v0.2.7
[0.2.6]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.5...v0.2.6
[0.2.5]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.4...v0.2.5
[0.2.4]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.3...v0.2.4
[0.2.3]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.2...v0.2.3
[0.2.2]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.1...v0.2.2
[0.2.1]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.2.0...v0.2.1
[0.2.0]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.5...v0.2.0
[0.1.5]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.4...v0.1.5
[0.1.4]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.3...v0.1.4
[0.1.3]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.2...v0.1.3
[0.1.2]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.1...v0.1.2
[0.1.1]: https://github.com/denzilrdz/esp32-s3-adblock/compare/v0.1.0...v0.1.1
[0.1.0]: https://github.com/denzilrdz/esp32-s3-adblock/releases/tag/v0.1.0

---
name: web-ui
description: Design system and rules for every web page of the project - the dashboard (src/web/page/), the Wi-Fi setup portal (lib/core/portal/pages.cpp) and the GitHub Pages installer (installer/). Use before changing any of their HTML/CSS/JS, adding a chart, card, banner or setting, or styling a new page.
---

# Web UI

Four pages (plus a demo of the dashboard). All are hand-written HTML/CSS/vanilla JS with
**no external resources** (no CDN, web fonts from elsewhere, frameworks), because the CSPs
forbid them, the setup portal has no internet, and the dashboard lives in flash.

| Page         | File                    | Constraints                                                                                                                                                                                                                                                                               |
| ------------ | ----------------------- | ----------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Dashboard    | `src/web/page/`         | CSP: only the page's own two small scripts (by hash) and what they load (`'strict-dynamic'`), no `'unsafe-inline'` for scripts. Budgets below.                                                                                                                                            |
| Setup portal | `lib/core/portal/`      | Opened by phones' captive mini-browsers (iOS CNA: little JS): **must work without JS**. Written in pieces through `portal::Html`; every name through `text()`.                                                                                                                            |
| Help page    | `src/web/help/`         | `/help`, no login, same origin as the dashboard: CSP with the hash of its one script, no `'strict-dynamic'`. One document, at most 6 KB gzip, in the look of the setup pages. Every state of `pauseStateName()` needs a text in `help.js`.                                                |
| Installer    | `installer/index.html`  | CSP `script-src 'self'`: **no inline script**. `__VERSION__` is filled in by `tools/build_site.sh`. esp-web-tools vendored and hash-checked. `404.html`.                                                                                                                                  |
| Demo         | `installer/demo/api.js` | The dashboard on Pages at `/demo/`, built by `tools/build_demo.py` (scripts and font as files next to it, CSP `script-src 'self'`). `api.js` loads first and answers `/api/*` in the browser with simulated traffic: **a new dashboard endpoint or field needs a matching answer there**. |

`tools/test_web_pages.py` checks size, CSP, no markup from strings, no external loads and one
single place for POSTs. `tools/test_dashboard_script.py` runs parts of the script in Node,
`tools/test_dashboard_logic.py` all of it: tables of what each button sends and each answer says.
A new button gets a line there. To see whether a test holds, put one
wrong line into the page and run them: something has to fail.

# Dashboard

## Files and build

`src/web/page/`: `index.html` (shell), `page.css`, `head.js` (theme before the first paint),
`load.js` (loads the script, retries) and the script, joined in the order of `SCRIPT` in
`tools/web_page.py` into one scope (so top-level names must be unique across all files; a test checks only `function` names): `ui.js` (DOM, motion, colour
menu), `data.js` (asking the blocker, time, words; no drawing), `parts.js` (cards, fields,
dialogs), `entry.js` (login, restart, update, first steps), `check.js` ("Is it working?"), `home.js`, `activity.js`,
`family.js` (profiles, shown on Devices), `help.js` (requests of the help page, shown on Devices), `follow.js` (second blocker), `devices.js`, `blocking.js`, `settings.js`, `main.js` (page change, start).

`tools/embed_page.py` minifies and gzips them into a generated `page_gz.h`. Three files go out:

| Address           | Content                | Cache                  | Budget (gzip) |
| ----------------- | ---------------------- | ---------------------- | ------------- |
| `/`               | HTML, CSS, two scripts | fetched on every visit | 12 KB         |
| `/a-<hash>.js`    | the script             | a year, name = content | 80 KB         |
| `/f-<hash>.woff2` | Outfit, Latin, 300–500 | a year, name = content | about 13 KB   |

Colours use `light-dark()`. `web_page.py` adds an `@supports not` block with the same colours for
browsers without it, made from `page.css`: nothing to do by hand. A selector that some browsers
don't know (`::picker()`) needs a rule of its own, as it takes a whole list with it. Without
popovers the colour menu is left out; _Settings → Appearance_ has the same.

A fourth file needs a reason: 16 sockets in total, one web task. `/` and the script always
go out gzipped: scripts that read them need `curl --compressed`.

## Look

The owner approved this look and turned down earlier ones as machine-made. Keep to it:

- Black page, near-black cards with a radius of 30 px, big thin numbers, **one or two filled
  cards per page** in the accent colours. Pills for buttons and states. Only what can be
  pressed or floats has a shadow and a soft gradient; cards lie flat, with a fine edge of light.
  No emoji.
- Every card starts with a quiet title, then its number or answer, then one sentence that
  says what it means. No bare numbers.
- Words of the house, not of DNS: "blocked", "lookups", "let through", "sent on". Technical
  terms only under _Technical details_. `plain()` in `data.js` turns server texts into these
  words; a new server text the user can see needs a line there.
- Status = colour **and** icon **and** words.
- The link to the author is at the foot of _Settings_, not on every page. Links to other sites:
  `target="_blank"` with `rel="noopener noreferrer"`, or the blocker's address is passed on.
- No dead ends: something that isn't there (charts without `/api/history`) leaves no hole and
  no "coming soon".
- Confirm only what destroys, restarts or cuts off the device you are using (`ask()`), otherwise act and offer _Undo_ (`toast()`). Where it can do harm or can't be
  undone (`erases`), Cancel is the filled button and has the focus.

## Colours

Tokens in `page.css`, each a `light-dark()` pair, so theme and accent are independent:
`--pg` page, `--card`, `--in` (sunken: fields, notes), `--ink`, `--sub` (quiet text),
`--a1`/`--o1` first accent and the text on it, `--a2`/`--o2` second, `--g` good, `--err` bad.
On a filled area use `--on` (text) and `--inv` (area), never fixed colours.

Accents: Ocean (default), Citrus `p2`, Coral `p3`, Lavender `p4`, Ember `p5`, Mono `p6`, on
`:root[data-pal]`; dark, light or same as the device on `:root[data-theme]`. Kept per browser
(`localStorage` `pal`, `theme`). The header button opens the colour menu with one click, the
Appearance card has the same choice. A new accent: the token block, the list in `ui.js`, and
the check below in both themes. Text needs 4.5:1 (3:1 from 24 px).

`blocked` is always the first accent, `let through`/`sent on` the second, `from memory`
hatched. Hatching or a dotted line carries the difference where colour can't.

## Building blocks

- `h(tag, props, ...children)` and `s()` (SVG) make elements; children are **text**, never
  markup. `morph()`/`kids()` change what is on the page into the new version, so focus,
  scrolling and open menus survive the next answer. Give items in changing lists a `data-id`, and
  what can have the focus a `k` (`data-k`), so that both are found again.
- `card()`, `btn()`, `sm()`, `rnd()` (round icon button; label required), `seg()`, `fld()` (label,
  help and error of a field), `sel()` (dropdown), `drop()` (choose or drop a file), `sheet()`/`ask()` (dialogs), `note()`, `toast()`, `table()`.
- `label(ip)`, `dic(d)` (a row of `devices()`, not an address), `mineTag(ip)` are the only places that name a device or draw its circle.
  What a row changes goes to the device it shows: `target(d)` picks hardware or IP address, and
  `moved(d)` stops it if the address has another owner by now. Never look the device up by IP alone.
- `found` and `foundType` are what a device says about itself, so anybody can forge them. The owner's `name` and `type` win,
  each by itself: `nameOf(c)` for what is shown, `foundName(c)` for "it is only a claim". The list, a request and the form of a
  profile say so in words; a found name like another one gets its address (`label()`), the owner's names never change
  because of it. Who the owner knows goes by `name` alone. A found kind is a guess and said as one
  (`guess()`), and never stored unless the owner chose it. A kind that isn't in `KINDS` gets no icon and no word.
- Every chart has its main numbers in text and a table behind the button in its corner: that is
  the way for keyboards and screen readers, the chart itself takes only pointers.
- Dropdowns for anything with a known set of values; an unknown stored value is added as
  an option instead of silently showing the first one. Time zones: the table in `settings.js`
  (label | POSIX string | IANA names); check new ones against nayarsystems/posix_tz_db.
- Targets are at least 44 px, 320 px wide is the smallest screen, `prefers-reduced-motion`
  turns motion off.

## Asking the blocker

- The list that is set (`blocklist.url`) isn't always the one that blocks (`from`), and `downloading` says when
  to look again (ARCHITECTURE.md §6.3). `watchList()` tells how a download asked for here went,
  `failWords()` never claims more than these fields say. A new list goes into `LISTS` (`blocking.js`).
- "Is it working?" (`check.js`) may never sound surer than what it saw (ARCHITECTURE.md §5.10). Its
  states and words are a table in `test_every_answer_of_the_check`; change both together.
- One request at a time, for everything: `round()` in `data.js` picks what is most overdue for
  the open page, one request every 10 s. The charts come from `GET /api/history`, where the board
  counts hours for 8 days and keeps the totals of 30 finished days (ARCHITECTURE.md §4.5; a day known only in part is hatched
  and says so, never drawn like a quiet one); the page only keeps the last answer times of the
  providers and lookups per minute, until it is closed. A new kind of data goes into `wants()` and `ASK`,
  never into a timer of its own. `begin()` (after a login) clears every wait.
- Every change goes through `post()` (the only one that sends a POST, with
  `X-Requested-With: adblock`), mostly as `act()`. **Any 401 means "session ended"**: a route
  that turns down a value the user typed answers 400, not 401.
- `kids()` leaves forms alone (`_keep`): what is typed stays. A search field stays while it has the
  focus (`inUse()`).
- No time or counter in the label of a button that sends at once ("No (12 s)"): it changes under the
  finger, and a screen reader says it again and again. Put it into the text next to the button.
- Messages: `toast()` puts them into the `.toast` of the open dialog or of the page. Errors stay until they are closed. Those places
  never move, or a screen reader misses what is said in them.
- What a session has read is dropped in `forget()` (`entry.js`): a new variable that keeps
  answers belongs there.
- `load.js` carries the script's SHA-256 (`{{sum}}`, filled in by `web_page.py`). Keep it and the time in the address of the retries: they stop a script that another device left in the browser's cache.
- Never offer what the blocker is known to refuse. `noStore()` (storage can't be read: every change of lists,
  sites, redirects, names and pauses answers 507), `mute()` (DNS isn't running) and the `…Incomplete` fields say
  so. Leave the button out and give the reason once; show no number that nobody knows then.
- Before something is sent that goes by an IP address, replaces an uploaded list, or replaces a whole list or field
  that someone else may have changed, read the state again with `sure()`. Send nothing if that fails, or if it isn't
  any more what the user saw: also where a device is now, if the change takes it out of another profile (`place()`). A refused read (503) counts as failed, although the page still has the older answer.
- A form that takes a while to fill in gives `sheet()` its `changed()`: then taps beside it do nothing, and Cancel
  and Escape ask first.
- Requests of the help page (`help.js`): anybody at home can send one, so nothing opens by itself (only the number in the
  menu), new ones come at the end, and no row goes away or shrinks while the page is open. What sends at once there goes through `calm()`: it only sends if the button has stood at its place for a second, whatever moved it, and says so otherwise. Add such buttons to the selector in `stands()`. "Always" asks again and
  names the site; long names wrap with the end in bold (`nm()`). Offer a rule only if the blocklist itself blocks the name.
- Profiles (`family.js`): show the blocker's `untilText`, never a time converted from `until`; always send `was`
  (the name as it was read). `was` only protects against another name:
  the form compares each field that it sends with the blocker's (`clash()`). It sends only what was changed. After a
  clash it keeps what is typed, says what is different, and the next save sends everything that it shows. Numbers of
  profiles are used again. Times are the blocker's: `wall()`, not the browser's clock. A profile is JSON: `post()` sends a string as such.
  Never offer _Allow_ against a limit, and no text may sound like full protection.
- Second blocker (`follow.js`): while `follows()`, what is copied can only be changed on the main blocker. A new part that
  changes something copied goes into `lock()` (switches, choices) or leaves its button out, with `copied()` once in the card;
  a new copied setting also goes into `COPIED`. What stays free: what ends by itself, and what belongs to this blocker.
- With two blockers (`twin()` names the other one) no text may advise to remove the second DNS server or to leave it
  empty: that undoes the owner's setup. `follow: "main"` only means that a key exists: a second blocker counts if it has
  asked in the last 30 minutes. Otherwise say both cases, and never "all is well" by itself.
- A setting that holds at once goes through `setNow()`: one at a time, and after a failure the page reads what the
  blocker has. A new key is shown before anything else is asked for (`newSecret()`).
- A name can be blocked because of where it leads (`leadsTo`): then `rule` is about that target, and only the allow rule
  of the name itself opens it. With `noAnswer` the blocker can't say where it leads: never call such a name "not blocked".
- Keys (`showKey()`) are shown once: no key in an address, a log, the storage of the browser or a picture.
- Firmware chosen by hand: `askUnsigned()` asks each time. A download is never sent with `allow`.
- A 200 whose text says "not saved" or "not applied" is an error to the user (`isBad()`).

## Security (also security-checklist)

- Server data → `textContent`/`value`/attributes only. In C++ (portal) every scanned
  SSID goes through `portal::Html::text()`. Quote attribute values that may end in `/`:
  `fill=currentColor/>` parses as the colour `currentColor/` (use ` />`).
- Names of devices and sites come from the network: hostile text, also in attributes,
  the page title and file names.
- New dashboard routes: `route()` in `dashboard.cpp` (request-body limit), never
  `server.on()`. Form posts stay well under 8 KB; bigger data goes as a multipart
  file upload.
- New origins need a CSP change in `pageCsp()` (dashboard) or the installer `<meta>`:
  avoid. The dashboard CSP also sets `base-uri 'none'`, `form-action 'self'`,
  `object-src 'none'`; the installer's `frame-ancestors` in a `<meta>` tag is ignored
  by browsers (GitHub Pages can't send headers).

## Preview without a board

Build the demo and open it (`?state=noclock` and `?state=damaged` show these states): `python3 tools/build_demo.py <dir> 0.10.0`, then serve `<dir>`
over HTTP. Its login accepts any password. Never build a preview or picture from a real `/api/stats`: it has
the names and addresses of the devices at home. To see a state (a problem, an empty list, a full
memory), wrap `fetch` after `api.js` and change the answer.

Check 390 and 1280 px, dark and light, and every accent on Home before committing. The
real CSP isn't in the demo: `script_sources()` in `tools/web_page.py` gives the hashes to
serve the page with the policy of `pageCsp()`.

**README / link-preview images** (`docs/img/*.png`, `installer/social-preview.png`): capture
the demo with headless Chrome at 1280 px, then compress to a 256-colour palette with Pillow's
`FASTOCTREE` quantizer (`MEDIANCUT` shifts the colours). Where that draws steps into soft shadows (light theme),
keep the most frequent colours as they are, median-cut the rest and map each pixel to the nearest one.

The two tilted pictures (`docs/img/hero.webp`, also on the installer, and `installer/social-preview.png`) come from
`tools/hero/`: serve a folder with `scene.html`, the demo as `demo/` and the pictures of `capture.js` (Playwright;
it also returns the numbers for `vals`), put the font's name from `demo/` into the scene, open `scene.html?v=hero` (1600 × 1200, scale 2) and `?v=cover`
(1280 × 640) and take a screenshot with `omitBackground` once the title is `done`. Pillow: hero cropped, 2000 px wide, WebP quality
86; cover as PNG. The columns are the real numbers of the chart. The link preview is also uploaded by hand in the repository settings.

Headless gotchas: the viewport is never narrower than **500 px** whatever
`--window-size` says, so set a phone's width with
`Emulation.setDeviceMetricsOverride` over the DevTools protocol. For a fixed look, set `localStorage` `theme` (`dark`, `light`) and `pal` (`p1`…`p6`) before
the page script runs.
Pillow isn't in `.venv`: `uv run --no-project --with pillow python compress.py`.

# Setup portal

The same look as the dashboard, but with its own small style sheet in `pages.cpp`: Ocean colours
only, dark first, light with the phone, system font. The dashboard's tokens don't apply to it.

- Blue panel (`panel()`: three arcs, 0 to 3 full = progress, 0 = something is wrong), then
  cards `.c`, notes `.nt` (red outline + icon; `.i` for information), rows `.nw`, buttons
  `.bt` / `.b2`, fields `.t` with a label above and a line `.h` below.
- Name: "S3 AdBlock"; in sentences "the blocker". A "device" is a phone or TV.
- CSS that phones from about 2017 understand: no `:has()`, `color-mix()`, nesting, `gap`.
- A control that needs a script starts `hidden` and the script shows it.
- Never claim more than the board knows ("probably the wrong password", ARCHITECTURE.md §9.1).
- About 10 KB with 10 networks. `test_portal` checks size, words and hostile names. To look at
  it: a small host program that calls `portal::Flow` and `render()`, in Chrome at 390 and
  320 px, dark and light, and with scripts off.

# Installer

`index.html` and `404.html` look like the dashboard: Ocean only, dark first, light with the OS
(`@media (prefers-color-scheme: light)`). They have their own copy of the setup pages' colours, so change
both files together: `--a` (accent; `--oa` text on it), `--err`, `--card`, `--in` (inset), `--sub` (quiet text), `--pg`, `--ink`,
`--ln` (outline of a control), `--e` (edge of a card). Font: the `system-ui` stack.

- Blue `.panel` with the board and the headline, `.card` beside and below it, `.btn` / `.btn.quiet`, `.note` (red
  outline) for a browser that can't install, `.steps`, `details` for help. `.two` and `.three` are grids from 900 px,
  one column below. Buttons are at least 50 px high.
- The install button comes first. Few words, the same as in the README; what installing removes stays beside the button.
- Links into the demo (`demo/#devices`) must name a page of the dashboard: `test_links_into_the_demo_lead_somewhere`.
- The author's link and the link to the project page keep their `ref`.

# Design guidelines

How the dashboard looks and speaks, and which parts to build it from. For everybody who changes a page or adds
one. Try each part in the [demo](https://denzilrdz.github.io/esp32-s3-adblock/demo/).

Files, size limits, requests to the blocker and security are in the skill `web-ui`
(`.claude/skills/web-ui/SKILL.md`), which also covers the setup pages and the installer. Where a value is given here, the code is
right if they differ: colours and sizes in `src/web/page/page.css`, parts in `src/web/page/parts.js` and `ui.js`.

## Principles

1. **The answer first.** A card starts with a quiet title, then its number or answer, then one sentence that says what it
   means. No bare numbers.
2. **Words of the house, not of DNS:** "blocked", "lookups", "let through", "sent on". Technical terms only under
   _Technical details_.
3. **Never sound surer than the blocker is.** Say what isn't known, and show no number that nobody knows.
4. **No dead ends.** Each problem names the next step. What isn't there leaves no hole and no "coming soon".
5. **Act, then offer _Undo_.** Ask first only for what destroys, restarts or cuts off the device you are using.
6. **Nothing by colour alone.** A state has a colour, an icon and words.

## Look

The owner approved this look and turned down earlier ones as machine-made. Keep to it:

- Black page, near-black cards, big thin numbers, and **one or two filled cards per page** for what matters most there.
- Cards lie flat, with a fine edge of light. Only what can be pressed or floats has a shadow and a soft gradient.
- Pills for buttons and states. No emoji.
- No eyebrow labels in capitals, no decoration that says nothing, no card just to fill a gap.
- The link to the author is at the foot of _Settings_, not on every page.

### Sizes

| What             | Value                                                                                                     |
| ---------------- | --------------------------------------------------------------------------------------------------------- |
| Font             | Outfit, 300 to 500; 300 for big numbers and titles, 400 for text, 500 for emphasis                        |
| Text             | 16 px, line height 1.4; quiet text 14 to 15 px, 12 px and up, 11.5 px in the menu of the smallest screens |
| Number of a card | `big()`: about 50 px, more on wide screens                                                                |
| Title of a sheet | 28 px                                                                                                     |
| Corners          | cards 30 px (`--r`), sheets 32 px, buttons half their height                                              |
| Targets          | at least 44 px; a button is 46 px high                                                                    |
| Widths           | 320 px is the smallest screen; two columns and more from 900 px                                           |

### Motion

Short, and only to show what changed: `--t1` 0.12 s for a press, `--t2` 0.24 s for a sheet, `--t3` 0.42 s for a chart,
with the curve `--e`. `prefers-reduced-motion` turns it off. Nothing moves by itself to get attention.

## Colours

Tokens in `page.css`, most of them a `light-dark()` pair, so theme and accent are independent. Use the token, never the value:

| Token           | For                                                                        |
| --------------- | -------------------------------------------------------------------------- |
| `--pg`          | The page                                                                   |
| `--card`        | A card, a sheet                                                            |
| `--in`          | Sunken: fields, notes, a row of numbers                                    |
| `--ink`         | Text                                                                       |
| `--sub`         | Quiet text                                                                 |
| `--a1`, `--o1`  | First accent and the text on it. `blocked` is always this one              |
| `--a2`, `--o2`  | Second accent and the text on it. `let through` and `sent on`              |
| `--g`, `--err`  | Good, bad                                                                  |
| `--on`, `--inv` | On a filled area: its text, and the area itself. Never fixed colours there |

- `from memory` is hatched. Hatching or a dotted line carries the difference where colour can't.
- Accents: Ocean (default), Citrus `p2`, Coral `p3`, Lavender `p4`, Ember `p5`, Mono `p6`, on `:root[data-pal]`; dark, light or
  same as the device on `:root[data-theme]`. Kept per browser (`localStorage` `pal`, `theme`). The header button opens
  the colour menu with one click; the Appearance card has the same choice.
- A new accent: the token block, the list in `ui.js`, and every page checked in both themes.
- Contrast: text 4.5:1, from 24 px on 3:1.

## Parts

Look here before you build something new.

| Part                      | Use it for                                                             |
| ------------------------- | ---------------------------------------------------------------------- |
| `card()`, `head()`        | A card and its title                                                   |
| `big()`, `say()`, `sub()` | The answer, the sentence below it, quiet text                          |
| `pill()`                  | A state: colour, icon, words                                           |
| `btn()`, `acts()`         | A button; the row of buttons at the foot of a card                     |
| `sm()`, `rnd()`           | A small button in a row; a round one with an icon only (needs a label) |
| `set()`, `row()`          | A list of settings; a row with name, explanation and control           |
| `tgl()`, `seg()`, `sel()` | On or off; two to four choices that are all visible; a longer list     |
| `fld()`, `form()`         | A field with label, help and error; a form                             |
| `drop()`                  | Choose or drop a file                                                  |
| `sheet()`                 | A dialog: from below on a phone, in the middle on a computer           |
| `ask()`                   | A question with one verb                                               |
| `toast()`                 | What just happened, with _Undo_ where that is possible                 |
| `note()`                  | Something that needs attention now, at the top of the page             |
| `table()`                 | The numbers behind a chart                                             |
| `none()`                  | An empty list: what would be here, and how it gets there               |

### Buttons

| Look                 | For                                                              |
| -------------------- | ---------------------------------------------------------------- |
| `main`               | The one thing to do here. One per card or sheet                  |
| no class             | Everything else on a card                                        |
| `main inv` and `gh1` | The same two on the filled card of the theme's opposite (`c-in`) |
| `bk` and `ol`        | The same two on a card in an accent colour                       |

- **A button without a class can't be read on a filled card.** Look at it in both themes.
- At most two buttons in the row at the foot of a card, so that it stays one line at 320 px. A third one goes to what it
  belongs to, as _What's new_ beside the version number.
- The label is a verb or the name of what opens. While it works it says so (`work()`).
- Where it can do harm or can't be undone, _Cancel_ is the filled button and has the focus.

### Sheets

- Title, content, then the buttons. The way out is always visible: long content scrolls in an area of its own, which can be
  reached with the keyboard (`.wn`).
- Escape and a tap beside it close it. A form that takes a while to fill in asks first.
- The focus goes back to the button that opened it.

### Charts

- The main numbers are in the text above, and a table is behind the button in the corner: that is the way for keyboards
  and screen readers.
- Say in words what is missing or only partly known.

### Lists and choices

- Dropdowns for anything with a known set of values. An unknown stored value is added as an option, instead of silently
  showing the first one.
- Errors stay until they are closed, and name what to do.

## Words

- Short sentences, plain verbs, sentence case. "The blocker", not "the device"; a "device" is a phone or TV.
- Say what happens: "Websites won't load at home for a short time", not "Service interruption".
- No blame, no "please", no "successfully". Don't apologise in errors: say what happened and what to do.
- Curly apostrophes (’) in the page's texts.
- Release notes are read in the dashboard too (_Settings → Update → What's new_): start with what changes for people at home, keep each
  point to one to three sentences, put details for scripts last.

## Before you commit

- [ ] 390 and 1280 px, dark and light; 320 px if something got wider. No sideways scrolling.
- [ ] Every accent, if you touched colours or a filled card.
- [ ] With the keyboard only: everything can be reached, the focus is visible, and it comes back after a sheet.
- [ ] Long names, an empty list, no answer, and an older blocker that doesn't send the field.
- [ ] The demo answers the new request (`installer/demo/api.js`).
- [ ] The tests of the skill `web-ui` pass.

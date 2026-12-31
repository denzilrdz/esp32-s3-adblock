---
name: build-flash
description: Build, flash and monitor the firmware. Use when compiling the esp32s3 env, uploading over USB or OTA, building a factory image, finding the board's serial port on macOS, looking up the first-boot setup, or fixing upload and boot errors.
---

# Build and flash

Main target is `esp32s3` (ESP32-S3-DevKitC-1, WROOM-1-N16R8). Config:
[platformio.ini](../../../platformio.ini); partitions:
[partitions_16MB.csv](../../../partitions_16MB.csv). ESP32-S3 only.

## First-time setup

```bash
tools/setup-dev.sh                          # pinned tools in .venv (uv) + git hooks
cp src/secrets.example.h src/secrets.h      # gitignored; first-boot defaults only
```

`secrets.h`: optional Wi-Fi; `WEB_PASS` only works if it is a real 10+ char password
(otherwise it is chosen on the setup page, or set with the serial setup code); `OTA_PASS`
(also 10+ characters) enables ArduinoOTA.

## Build

```bash
pio run -e esp32s3            # the firmware (also the default env)
pio run -e esp32s3 -v         # verbose: flags, sdkconfig dir (must be qio_opi)
tools/make_factory.sh         # .pio/build/esp32s3/factory.bin, flashable at 0x0
```

The size report's `Flash:` is the percentage of one 4 MB OTA slot. The version is
`FW_VERSION` in `platformio.ini`.

## USB upload (board connected)

```bash
pio device list                              # find the port
pio run -e esp32s3 -t upload                 # firmware; settings and list stay
pio run -e esp32s3 -t erase                  # wipes everything, see below
pio device monitor -e esp32s3                # 115200 baud, esp32_exception_decoder
```

**A board in use:** is its Wi-Fi or password only in the running image (`src/secrets.h`)? Then a build
with other or placeholder values takes it offline or locks its owner out, and after a USB upload
nothing rolls back. Check first: skill `board-test`, step 1.

**Ask the owner before `-t erase`.** It removes the firmware, Wi-Fi, passwords, settings, blocklist,
rules, bans, device names, rewrites and charts; the board does nothing until the next upload. Only
part of that is in a settings export (skill `board-test`).

The DevKitC-1 has **two USB-C ports**:

- `UART` (CP210x/CH343 bridge): **the firmware log (setup code, PSRAM, Wi-Fi, DNS)
  only appears here.** With macOS's built-in driver a CH343 shows up as
  `/dev/cu.usbmodem<serial>`; with the WCH driver as
  `/dev/cu.wchusbserial-*`; a CP210x as `/dev/cu.usbserial-*`.
- `USB` (native USB-Serial-JTAG): `/dev/cu.usbmodem101`-style names, chip reports
  `USB mode: USB-Serial/JTAG`. Flashing works; it only carries ROM boot messages and
  framework errors, not our log (`ARDUINO_USB_CDC_ON_BOOT` is 0).

**No port at all / LED off or blinking:** on some boards a USB-C port only works
with the plug one way round (missing CC resistor): flip the plug. A charge-only
cable also shows nothing in `system_profiler SPUSBDataType`.

`-t upload` also writes `boot_app0.bin` over otadata: slot `app0` runs next, without a trial or
rollback. Stop any logger first, or the port is busy. Logging without restarting the board: skill
`debugging`.

Fix the port with `upload_port = /dev/cu.usbserial-XXXX` in a gitignored
`platformio_override.ini` (`[env:esp32s3]` section), or pass `--upload-port`.

**Only on a new board:** `pio run -e esp32s3 -t uploadfs` preloads a v2 list from
`data/blocklist.bin` without network. It replaces the whole file system, so rules, bans, device
names, rewrites and charts are gone. On a board in use: only with the owner's consent and after an
export. Normally the device downloads the list itself.

## First boot

1. No Wi-Fi configured: join the `S3-AdBlock-XXXX` AP from a phone, pick a network
   and choose a dashboard password (10+ chars). Then log in at `http://s3adblock.local` as
   `admin`.
2. Wi-Fi from `secrets.h` skips the setup page: the serial log prints a one-time setup
   code. Log in as `admin` with the code, set a password.

## OTA

The same check as for USB comes first.

- Dashboard: _Settings → Update → Use a file_ with `.pio/build/esp32s3/firmware.bin`.
  Your own build has no signature, so a board whose firmware has signing keys asks first.
- Script: `tools/board_update.py <host> <netrc> .pio/build/esp32s3/firmware.bin --unsigned` uploads and waits
  until the image is kept (skill `board-test`). `--unsigned` is only for your own builds and for 0.10.0 or
  older: a later release without a signature was cut or changed.
- API:
  `curl --netrc-file <netrc> -H 'X-Requested-With: adblock' -F 'f=@.pio/build/esp32s3/firmware.bin' 'http://s3adblock.local/api/firmware?allow=unsigned'`.
  Sessions live in RAM: the reboot after the upload logs every browser out.
- Network: `pio run -e esp32s3 -t upload --upload-port s3adblock.local --upload-protocol espota --upload-flags="--auth=<OTA_PASS>"`.
  The one place where a password goes on a command line (espota takes it no other way), where
  other users of the computer and the shell history can see it.

A new image is on trial first and is rolled back if it isn't healthy: times and conditions in
ARCHITECTURE.md §9 (_Rollback_), code in `maintainOtaHealth()` (`src/main.cpp`).

## Common errors

| Symptom                                                  | Fix                                                                                                |
| -------------------------------------------------------- | -------------------------------------------------------------------------------------------------- |
| `Failed to connect to ESP32-S3: No serial data received` | Hold **BOOT**, tap **RST**, release BOOT, retry. Try the other USB-C port or a data-capable cable. |
| `Could not open port ... Resource busy`                  | Close `pio device monitor` or other apps using the port.                                           |
| Port not listed on macOS                                 | Use a data cable. For CH343 boards, install the WCH driver only if no `cu.wchusbserial*` appears.  |
| Boot loop, `PSRAM ID read error`                         | `memory_type` must be `qio_opi` for N16R8, never `opi_opi`.                                        |
| `[ERROR] No PSRAM found` in the boot log                 | Same as above, or `-DBOARD_HAS_PSRAM` missing, or not an N16R8 module.                             |
| `program size ... greater than maximum allowed`          | Check `board_build.partitions` for the env.                                                        |
| espota auth failed / OTA not listening                   | `OTA_PASS` must be 10+ chars (and match `--auth`); check the boot log.                             |
| `AttributeError: ... 'resultcallback'`                   | PlatformIO too old: use `.venv/bin/pio` (pinned 6.2.0).                                            |

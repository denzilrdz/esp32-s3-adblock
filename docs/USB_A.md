# USB-A Pocket Dongle S3

This guide is for the [USB-A Pocket Dongle S3](https://www.aliexpress.com/item/1005009024098181.html)
with **16 MB flash and 8 MB octal PSRAM** (N16R8). The firmware target is `esp32s3_usb_a`. It enables the ESP32-S3's
native USB Serial/JTAG CDC console at boot, rather than routing the application
log to UART0. The integrated LCD backlight is switched off at startup; this build does not
include a display driver.

The USB-A connector can power the blocker from a stable 5 V USB supply (including
a router's USB port). Wi-Fi, not USB, carries DNS and dashboard traffic. For
initial flashing and serial logs, use a computer with a data-capable USB port.

## Build the firmware

Use PlatformIO, Python 3.11+ and the repository's pinned development tools.

```bash
tools/setup-dev.sh
test -f src/secrets.h || cp src/secrets.example.h src/secrets.h
.venv/bin/pio run -e esp32s3_usb_a
tools/make_factory.sh factory-esp32s3-usb-a.bin esp32s3_usb_a
```

Leave the Wi-Fi and password placeholders in `src/secrets.h` for a device you
are giving to someone else. It can be provisioned entirely through the setup
portal and dashboard.

The build workflow also uploads a `firmware-esp32s3-usb-a` artifact containing
the two images and `SHA256SUMS`. When available, verify the checksums in the
extracted artifact directory (`sha256sum -c SHA256SUMS` on Linux or
`shasum -a 256 -c SHA256SUMS` on macOS).

| Image | Use |
| --- | --- |
| `factory-esp32s3-usb-a.bin` | First installation or recovery via USB, at offset `0x0`. |
| `firmware-esp32s3-usb-a.bin` (CI), or `.pio/build/esp32s3_usb_a/firmware.bin` (local build) | Application-only image for manual dashboard updates. |

The factory image includes the bootloader, partition table, OTA data and first
application slot. Use it for a fresh installation; do not use it to update a
configured device if you want to preserve settings.

## First installation

1. Open the [Espressif web flasher](https://espressif.github.io/esptool-js/) in
   Chrome or Edge on a computer. Connect the dongle and select its USB serial port.
2. Connect to the chip (ESP32-S3). Add the USB-A **factory** image at address
   `0x0`. Flash it, wait for verification, then reset or reconnect the dongle.
   If connection fails and the board exposes BOOT and reset controls, hold BOOT,
   reset, release BOOT and try again. Close the serial monitor before flashing.
3. Reconnect to the native USB serial console at 115200 baud. With PlatformIO:
   `.venv/bin/pio device monitor -e esp32s3_usb_a`. Look for the firmware boot
   message and PSRAM size. The one-time setup code is only needed if Wi-Fi
   was configured in `secrets.h` and no dashboard password was set.
4. Join the open Wi-Fi network `S3-AdBlock-XXXX`, where XXXX identifies your
   device. If the captive portal does not open, visit `http://192.168.4.1`.
   Select your 2.4 GHz Wi-Fi network, enter its password and choose a
   dashboard password of at least 10 characters.
5. On the normal network, open `http://s3adblock.local` (or its IP address).
   Log in as `admin` with the dashboard password you chose during setup. If
   Wi-Fi was preconfigured in `secrets.h`, use the one-time serial setup code
   to log in and set the password instead. Configure the hostname if you are
   using multiple devices.
6. Continue with the [router setup guide](ROUTER_SETUP.md).

If you move a configured dongle to a different network, use
_Device → Maintenance → Forget Wi-Fi_ while it is still reachable and join the
setup access point after the reboot. If it is not reachable, hold BOOT for 10
seconds while the dongle is running, then release it.
Holding BOOT while powering on enters flashing mode instead. Do not erase all flash just to
change Wi-Fi: a full erase also removes saved settings and the blocklist.

## Updating an existing dongle

1. Download or build the **application-only USB-A** image.
2. Log into the dashboard and open _Device → Install a firmware file manually_.
3. Select the application image and click _Flash firmware_. Wait for the
   device to restart and log in again. The OTA mechanism retains Wi-Fi, settings,
   and the blocklist and can roll back if the new firmware fails its health check.

The automatic firmware release check is deliberately disabled in this target:
the standard update feed currently advertises UART firmware, not the USB-A image.
Do not install the standard UART firmware on the dongle. Automatic daily blocklist
updates continue as usual.

The standard one-click installer and tagged release workflow are unchanged. USB-A
images are presently available from source builds or CI artifacts; publishing
separately named versioned images in upstream releases and providing a
hardware-aware updater are follow-up release tasks.

## Hardware profile

The GPIO 38 backlight is active high and is switched off during setup. This
profile was tested on the linked N16R8 dongle; other USB-A ESP32-S3 boards may
have different wiring, flash sizes, and PSRAM configurations.

## Troubleshooting

- **No application log:** check that you flashed the USB-A image rather than
  the UART build, and reopen the CDC serial port after reset.
- **Flash verification fails:** check the USB port, close any active monitor,
  reconnect in bootloader mode, and try a lower baud rate.
- **Unexpected restarts or excessive heat:** check the USB supply and ventilation,
  then inspect the dashboard health information and serial log.

For normal network configuration, see [the main README](../README.md) and
[router setup](ROUTER_SETUP.md).

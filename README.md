# Pollen

A standalone, battery powered IrDA box for PDAs like the Palm. It has a small OLED screen, a rotary encoder and a few buttons, and runs the IrDA side itself, so the PDA needs nothing extra.

| ![The home screen with the clock, date and Wi-Fi network](docs/img/home-clock.png) | ![A file beaming to a Palm, with a progress bar, speed and time left](docs/img/home-beaming.png) | ![A call to the internet, with bytes in and out and a graph](docs/img/home-call.png) | ![Two PDAs found in front of Pollen](docs/img/beam-to.png) |
| --- | --- | --- | --- |
| ![The inbox list](docs/img/inbox.png) | ![The settings groups](docs/img/settings.png) | ![The Pollen screensaver](docs/img/saver-pollen.png) | ![A USB stick's files on Pollen's screen](docs/img/flash-drive.png) |

The screens on this page are drawn on a computer by the same code the device uses.

[What it does](#what-it-does) · [Quick start](#quick-start) · [Guides](#guides) · [Status](#status) · [Build from source](#build-from-source)

## What it does

| Feature | What it does |
| --- | --- |
| [Internet](docs/internet.md) | Pollen joins your Wi-Fi by itself, and the PDA dials up over IR to get online through it |
| [Files](docs/device.md#usb-drive) | Plug Pollen into a computer and it shows up as a USB drive. Files you put in `outbox` can be beamed to the PDA, and whatever the PDA beams lands in `inbox` |
| [Flash drives](docs/device.md#flash-drives) | Pollen can read a USB stick instead and beam files from it |
| [BBS](docs/internet.md#bbs) | A terminal app on the PDA can dial a BBS from Pollen's phone book |
| [TLS offload](docs/tls-offload.md) | Pollen does TLS for a PDA app that's too slow to do it itself, like pMail |
| [Web proxy](docs/web.md) | Pollen fetches today's web pages, HTTPS included, and turns them into plain HTML the PDA's browser can show |
| [Web pages](docs/web.md#settings-pages) | Settings and files from the PDA's browser or from your phone |

## Quick start

1. [Build the hardware](docs/hardware.md) and [flash the firmware](#build-from-source).
2. Join your Wi-Fi in **Settings > Wi-Fi > Network** (bottom left opens Settings).
3. On the Palm, [set up a connection](docs/internet.md#on-the-pda) and tap **Connect** to get online.
4. To beam a file, plug Pollen into a computer, put the file in `outbox`, then press top right on Pollen and pick it.

## Guides

| Guide | What's in it |
| --- | --- |
| [Build the hardware](docs/hardware.md) | Parts, the IrDA Click rework and wiring |
| [Use Pollen](docs/device.md) | Buttons, home pages, beaming, settings, typing, screensaver, status light, USB drive and flash drives |
| [Get online](docs/internet.md) | Wi-Fi, clock, dialling up from the PDA and calling a BBS |
| [Web proxy and settings pages](docs/web.md) | Browsing today's web and Wikipedia from the PDA, and Pollen's own web pages |
| [TLS offload](docs/tls-offload.md) | The request protocol for PDA apps and pairing for the secure IR link |
| [IR host protocol](docs/ir-host.md) | How a computer uses Pollen's IR port over USB, for syncing a PDA with Frondly or an emulated PDA in Frond |
| [Console commands](docs/console.md) | Every command on the serial console |

## Status

Work in progress. On a Palm T|X so far: beaming both ways at up to 115200, the USB drive, beaming from a flash drive, dial-up to the internet, and the screen, buttons and status light. The secure IR link for pMail is on the device but not yet tried with a PDA.

## Build from source

Needs ESP-IDF 5.5. From `firmware/s3`:

```sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Flash through the board's USB-UART port (CH343 on the N16R8), not the S3's own USB port.

The IrDA stack in `firmware/irda` is plain C with no ESP-IDF calls. Its tests run on Linux with:

```sh
make -C firmware/irda/test
```

To see every screen on a computer, `make -C firmware/s3/preview` draws them to PNG files with the same code the device uses (needs libpng). `make -C firmware/s3/preview web` writes every web page to PNG files with headless Chromium.

## Credits

The BBS phone book and the settings pages you open from the PDA are ideas from [RetroModem](https://github.com/BjornB2/retromodem). The web proxy is an idea from [RetroWEB](https://github.com/BjornB2/retroweb), and its Wikipedia mode borrows ideas from [WikiReader](https://github.com/nsh07/WikiReader).

## Licence

GPLv3. See [LICENSE](LICENSE).

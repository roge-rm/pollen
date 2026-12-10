# Pollen

A standalone, battery powered IrDA box for PDAs like the Palm.

- Internet: Pollen joins your Wi-Fi by itself, and the PDA dials up over IR to get online through it.
- Files: plug Pollen into a computer and it shows up as a USB drive. Files you put in `outbox` can be beamed to the PDA, and whatever the PDA beams lands in `inbox`.

It has a small OLED screen, a rotary encoder and a few buttons, and runs the IrDA side itself, so the PDA needs nothing extra.

## Parts

- ESP32-S3 dev board with native USB (built on an N16R8, two USB-C ports)
- MikroE IrDA 3 Click (MIKROE-2871): Vishay TFDU4101 transceiver and Microchip MCP2122 encoder
- SSD1306 0.96" OLED (I2C)
- Clickable rotary encoder and four push buttons
- LiPo battery with a charge/boost board and a power switch
- Female to female jumper wires

## Click rework

The IrDA 3 Click comes with a 1.8432 MHz oscillator (Y1) on the MCP2122's 16XCLK pin, which fixes it at 115200 so it can't hear the 9600 discovery every PDA starts with. Pollen drives 16XCLK itself (16 times the baud rate) so it can change speed:

1. Remove Y1.
2. Wire MCP2122 (U1) pin 1 to the Click's unused header pin in the mikroBUS AN position.
3. Set the Click's power select to 3.3 V.

## Wiring

| Part | Pin | ESP32-S3 |
|---|---|---|
| Click | 3V3 / GND | 3V3 / GND |
| Click | RX (MCP2122 TX in) | GPIO 4 |
| Click | TX (MCP2122 RX out) | GPIO 5 |
| Click | RST | GPIO 6 |
| Click | AN (16XCLK after the rework) | GPIO 7 |
| OLED (SSD1306, I2C 0x3C) | SDA / SCL | GPIO 1 / 2 |
| Encoder | A / B / switch, common to GND | GPIO 15 / 16 / 17 |
| Buttons, other side to GND | top left, top right, bottom left, bottom right | GPIO 18, 8, 42, 41 |

The battery goes through the charge/boost board and power switch into the S3 board's 5 V pin.

## USB drive

Plug the S3's own USB port (the one wired to GPIO 19 and 20, not the CH343 one) into a computer and Pollen shows up as a USB drive. Whatever a PDA beams to Pollen lands in `inbox`. Put files you want to beam to a PDA in `outbox`.

Pollen and the computer take turns with the drive. While Pollen receives or sends a beam, or runs a console command that reads files, the drive goes away from the computer for a moment and comes back a second after, with any new file in `inbox`. If the computer is still copying a file when a beam starts, Pollen waits for it to finish, up to 10 seconds.

If the drive isn't formatted, the computer can format it, or type `format yes` on the console.

## Internet

Pollen joins your Wi-Fi and the PDA dials up to it over IR, as if it were a modem. PPP runs between the PDA and Pollen, and Pollen passes the PDA's traffic out through Wi-Fi. Plain HTTP pages work; HTTPS sites mostly don't, as old browsers can't do today's TLS.

Set the Wi-Fi network on the console (the CH343 port, 115200 baud, lines end in Enter):

```
wifi MyNetwork secret123
wifi "My Home Network" "pass word"
wifi CafeWiFi ""
```

Put quotes around a name or password with spaces, and use `""` for an open network. Pollen saves it and joins it again after a restart. `wifi` on its own shows the state, address and signal; `wifi off` forgets the network. The password is never shown.

Pollen sets its clock from the internet once it's on Wi-Fi, so beamed files get the right date. Set your time zone with `tz` and a POSIX TZ string, e.g. `tz EST5EDT,M3.2.0,M11.1.0` for Toronto or `tz PST8PDT,M3.2.0,M11.1.0` for Vancouver. The default is UTC.

On the Palm:

- Prefs > Connection: a new connection "Via IrCOMM to Modem" on Palm OS 3.5, or use the built-in "IR to Phone" on 4.x and later. "IR to a PC/Handheld" works too.
- Prefs > Network: service PPP, that connection, any phone number, any user name and password. Under Details, Query DNS on and IP Address automatic.
- Tap Connect.

The PDA gets 192.168.250.2, with Pollen at 192.168.250.1 and the Wi-Fi network's DNS server (or 1.1.1.1). If Pollen isn't on Wi-Fi the call still connects, and the internet comes once Wi-Fi does. `net` on the console shows the call and its byte counts.

## Building

Needs ESP-IDF 5.5. From `firmware/s3`:

```
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Flash through the board's USB-UART port (CH343 on the N16R8), not the S3's own USB port.

The IrDA stack in `firmware/irda` is plain C with no ESP-IDF calls. Its tests run on Linux with `make -C firmware/irda/test`.

## Status

Work in progress. Pollen talks to a Palm T|X at up to 115200, receives and sends beamed files, and shares its storage as a USB drive. Dial-up to the internet is written but not yet tried on a PDA. The screen and buttons come next.

## License

GPLv3. See [LICENSE](LICENSE).

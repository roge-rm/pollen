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
| OLED | SDA / SCL | GPIO 1 / 2 (planned) |
| Encoder | A / B / switch | GPIO 15 / 16 / 17 (planned) |
| Buttons | | GPIO 18, 8, 41, 42 (planned) |

The battery goes through the charge/boost board and power switch into the S3 board's 5 V pin.

## USB drive

Plug the S3's own USB port (the one wired to GPIO 19 and 20, not the CH343 one) into a computer and Pollen shows up as a USB drive. Whatever a PDA beams to Pollen lands in `inbox`. Put files you want to beam to a PDA in `outbox`.

Pollen and the computer take turns with the drive. While Pollen receives or sends a beam, or runs a console command that reads files, the drive goes away from the computer for a moment and comes back a second after, with any new file in `inbox`. If the computer is still copying a file when a beam starts, Pollen waits for it to finish, up to 10 seconds.

If the drive isn't formatted, the computer can format it, or type `format yes` on the console.

## Building

Needs ESP-IDF 5.5. From `firmware/s3`:

```
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Flash through the board's USB-UART port (CH343 on the N16R8), not the S3's own USB port.

The IrDA stack in `firmware/irda` is plain C with no ESP-IDF calls. Its tests run on Linux with `make -C firmware/irda/test`.

## Status

Work in progress. Pollen answers IrLAP discovery and connects to a Palm T|X at up to 115200. Service lookup, file beaming, and dial-up come next.

## License

GPLv3. See [LICENSE](LICENSE).

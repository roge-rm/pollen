# Pollen

A standalone, battery powered IrDA box for PDAs like the Palm.

- Internet: Pollen joins your Wi-Fi by itself, and the PDA dials up over IR to get online through it.
- Files: plug Pollen into a computer and it shows up as a USB drive. Files you put in `outbox` can be beamed to the PDA, and whatever the PDA beams lands in `inbox`.

It has a small OLED screen, a rotary encoder and a few buttons, and runs the IrDA stack itself, so the PDA needs nothing extra.

## Parts

- ESP32-S3 dev board with native USB (built on an N16R8, two USB-C ports)
- MikroE IrDA 3 Click (MIKROE-2871): Vishay TFDU4101 transceiver and Microchip MCP2122 encoder
- SSD1306 0.96" OLED (I2C)
- Clickable rotary encoder and a few push buttons
- LiPo battery with a charge/boost board and a power switch
- Female to female jumper wires

## Status

Not built yet.

## License

GPLv3. See [LICENSE](LICENSE).

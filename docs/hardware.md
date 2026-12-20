# Build the hardware

[Back to the README](../README.md)

## Parts

- ESP32-S3 dev board with native USB (built on an N16R8, two USB-C ports)
- MikroE IrDA 3 Click (MIKROE-2871): Vishay TFDU4101 transceiver and Microchip MCP2122 encoder
- SSD1306 0.96" OLED (I2C)
- Clickable rotary encoder and four push buttons
- LiPo battery with a charge/boost board and a power switch
- Female to female jumper wires
- USB OTG adapter, only for [flash drives](device.md#flash-drives)

## Click rework

The IrDA 3 Click comes with a 1.8432 MHz oscillator (Y1) on the MCP2122's 16XCLK pin, which fixes it at 115200 so it can't hear the 9600 discovery every PDA starts with. Pollen drives 16XCLK itself (16 times the baud rate) so it can change speed:

1. Remove Y1.
2. Wire MCP2122 (U1) pin 1 to the Click's unused header pin in the mikroBUS AN position.
3. Set the Click's power select to 3.3 V.

## Wiring

| Part | Pin | ESP32-S3 |
| --- | --- | --- |
| Click | 3V3 / GND | 3V3 / GND |
| Click | RX (MCP2122 TX in) | GPIO 4 |
| Click | TX (MCP2122 RX out) | GPIO 5 |
| Click | RST | GPIO 6 |
| Click | AN (16XCLK after the rework) | GPIO 7 |
| OLED (SSD1306, I2C 0x3C) | SDA / SCL | GPIO 1 / 2 |
| Encoder | A / B / switch, common to GND | GPIO 15 / 16 / 17 |
| Buttons, other side to GND | top left, top right, bottom left, bottom right | GPIO 18, 8, 42, 41 |

The battery goes through the charge/boost board and power switch into the S3 board's 5 V pin.

For flash drives, bridge the USB-OTG pads on the bottom of the board with solder so the port powers the stick. Leave the IN-OUT pads on the top open.

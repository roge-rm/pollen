# Pollen

A USB to IrDA bridge for beaming between real Palm (and other IrDA) devices and machines running in Frond.

It's an ESP32-S3 dev board with a MikroE IrDA 3 Click. The PC sees a plain USB serial port, and whatever speed the PC sets on it is the speed the IR side runs at, 9600 to 115200. The Click's MCP2122 does the IrDA pulse encoding, so the ESP32-S3 passes bytes through and makes the clock that sets the speed.

## Parts

- ESP32-S3 dev board with native USB (built on an N16R8, two USB-C ports)
- MikroE IrDA 3 Click (MIKROE-2871): Vishay TFDU4101 transceiver and Microchip MCP2122 encoder
- Female to female jumper wires

Plug the PC into the S3's own USB port, not the one through the CH343 serial chip.

## Status

Not built yet.

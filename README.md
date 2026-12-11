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

## Screen and buttons

The home screen shows the time, Wi-Fi, the IR link, a dial-up call, who has the USB drive, free space and the last thing that happened, like "Got memo.txt".

- Encoder: turn to move through a list, press to pick. On the home screen, press it for the inbox.
- Top left: back to the home screen.
- Top right: the outbox. Pick a file to beam it to the PDA in front of Pollen.
- Bottom left: settings (Wi-Fi, forget Wi-Fi, time zone, web password, phone book, screen timeout, contrast, format storage, info).
- Bottom right: cancel a beam or hang up a call. Press the encoder to confirm, anything else backs out.

Typing a password or network name: turn the encoder to a character and press to add it. Bottom left deletes, bottom right changes between lower case, upper case, digits and symbols (the next set is shown in the corner), top right is done and top left cancels.

The screen goes off after 2 minutes with nothing pressed (change it in settings). The first press only wakes it. A beam or a call coming in wakes it too.

## USB drive

Plug the S3's own USB port (the one wired to GPIO 19 and 20, not the CH343 one) into a computer and Pollen shows up as a USB drive. Whatever a PDA beams to Pollen lands in `inbox`. Put files you want to beam to a PDA in `outbox`.

Pollen and the computer take turns with the drive. While Pollen receives or sends a beam, or runs a console command that reads files, the drive goes away from the computer for a moment and comes back a second after, with any new file in `inbox`. If the computer is still copying a file when a beam starts, Pollen waits for it to finish, up to 10 seconds.

If the drive isn't formatted, the computer can format it, or type `format yes` on the console.

## Internet

Pollen joins your Wi-Fi and the PDA dials up to it over IR, as if it were a modem. PPP runs between the PDA and Pollen, and Pollen passes the PDA's traffic out through Wi-Fi. Plain HTTP pages work; HTTPS sites mostly don't, as old browsers can't do today's TLS.

To set the Wi-Fi network on Pollen, go to Settings > Wi-Fi. It scans and lists the networks, strongest first, with `*` for one that needs a password, `>` for the saved one and the signal as bars. Pick one and type its password, or pick Other... for a hidden network and type its name (leave the password empty if it's open). Pollen shows "Connecting to" the network, then its address, or why it couldn't join: wrong password, network not found, or no answer in 20 seconds. A new network is only saved once it works; if it doesn't, Pollen goes back to the one it had. Press to try again.

Or set it on the console (the CH343 port, 115200 baud, lines end in Enter):

```
wifi MyNetwork secret123
wifi "My Home Network" "pass word"
wifi CafeWiFi ""
```

Put quotes around a name or password with spaces, and use `""` for an open network. Pollen saves it and joins it again after a restart. `wifi` on its own shows the state, address and signal; `wifi off` forgets the network. The password is never shown on the console.

Pollen sets its clock from the internet once it's on Wi-Fi, so beamed files get the right date. Set your time zone with `tz` and a POSIX TZ string, e.g. `tz EST5EDT,M3.2.0,M11.1.0` for Toronto or `tz PST8PDT,M3.2.0,M11.1.0` for Vancouver. The default is UTC.

On the Palm:

- Prefs > Connection: a new connection "Via IrCOMM to Modem" on Palm OS 3.5, or use the built-in "IR to Phone" on 4.x and later. "IR to a PC/Handheld" works too.
- Prefs > Network: service PPP, that connection, any phone number, any user name and password. Under Details, Query DNS on and IP Address automatic.
- Tap Connect.

The PDA gets 192.168.250.2, with Pollen at 192.168.250.1 and the Wi-Fi network's DNS server (or 1.1.1.1). If Pollen isn't on Wi-Fi the call still connects, and the internet comes once Wi-Fi does. `net` on the console shows the call and its byte counts.

### BBS

A terminal app on the PDA (a Telnet or terminal app that dials through the IR modem) can call a BBS. Put the BBSes you want in `phonebook.txt` at the top of the drive, one a line:

```
# NUMBER HOST[:PORT] [raw] NAME
5551000 bbs.example.com:23 Example BBS
5552000 example.org:2323 raw Another BBS
strict off
```

Dial a number from the phone book (`ATDT5551000`) and Pollen connects to that BBS over Telnet; CONNECT comes once it's through, and BUSY or NO CARRIER if it isn't. Dashes and spaces in numbers don't matter. The port is 23 if you leave it out, and `raw` is for hosts that don't speak Telnet. Any other number goes to the internet as above, so your network settings keep working. With `strict on`, numbers that aren't in the phone book get NO CARRIER instead. Lines starting with `#` are left alone.

To call a host that isn't in the phone book, dial it: `ATDT bbs.example.com:23` (anything with a letter or a colon). `+++` then `ATH` hangs up, and the BBS hanging up gives NO CARRIER.

Pollen keeps a copy of the phone book and reads the file again each time it takes the drive back from the computer, so a change made on the computer counts from the next beam, `ls` or listing, and dialling never takes the drive.

If there's no `phonebook.txt`, Pollen writes one with examples after a format or when you first use `phone` on the console. On the console, `phone` lists the entries, `phone add 5551000 bbs.example.com:23 Example BBS` adds or replaces one, `phone del 5551000` takes it out and `phone strict on` or `off` sets strict. Settings > Phone book shows the list on Pollen's screen. While you're on a BBS the status screen shows its name.

## Web pages

Pollen has a few plain web pages, made to work in old Palm browsers (Blazer, Xiino, Eudora Web) as well as on a phone or computer.

- From the PDA while it's dialled in: http://192.168.250.1, no password.
- From Wi-Fi: http://pollen.local (or Pollen's address, shown by `wifi`), user `pollen` and the web password.

Wi-Fi can't use the pages until a web password is set, 4 to 64 characters. Set it on Pollen's screen in Settings > Web password, on the console with `webpass PASSWORD` (`webpass off` turns it off, `webpass` says if one is set), or on the Password page from the PDA.

- Status: time, Wi-Fi, the call, the IR link, who has the drive, free space and the last thing that happened.
- Wi-Fi: scan, pick a network or type one, and join. As on the screen, a new network is only saved once it works; reload the page to see how it went. Forget the saved one.
- Time: type a POSIX TZ string or pick a common one.
- Phone: the phone book, add, replace or delete an entry, and strict on or off.
- Files: the inbox and outbox with size and date. Tap a name to download it, Delete to delete it (it asks first), or upload a file to the outbox, up to the free space. A name that's taken gets `-1` and so on.
- Password: set or turn off the web password.

The file pages take the drive from the computer like a beam does and give it back after. If the computer is writing to it for more than a few seconds the page says to try again.

## Building

Needs ESP-IDF 5.5. From `firmware/s3`:

```
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Flash through the board's USB-UART port (CH343 on the N16R8), not the S3's own USB port.

The IrDA stack in `firmware/irda` is plain C with no ESP-IDF calls. Its tests run on Linux with `make -C firmware/irda/test`.

## Status

Work in progress. Pollen talks to a Palm T|X at up to 115200, receives and sends beamed files, and shares its storage as a USB drive. Dial-up to the internet works from the T|X. The screen and buttons are new and not yet tried on the device.

## Credits

The BBS phone book and the settings pages you open from the PDA are ideas from [RetroModem](https://github.com/BjornB2/retromodem).

## License

GPLv3. See [LICENSE](LICENSE).

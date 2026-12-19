# Pollen

A standalone, battery powered IrDA box for PDAs like the Palm.


| ![The home screen with the clock, date and Wi-Fi network](docs/img/home-clock.png) | ![A file beaming to a Palm, with a progress bar, speed and time left](docs/img/home-beaming.png) | ![A call to the internet, with bytes in and out and a graph](docs/img/home-call.png) | ![Two PDAs found in front of Pollen](docs/img/beam-to.png) |
|---|---|---|---|
| ![The inbox list](docs/img/inbox.png) | ![The settings groups](docs/img/settings.png) | ![The Pollen screensaver](docs/img/saver-pollen.png) | ![A USB stick's files on Pollen's screen](docs/img/flash-drive.png) |

- Internet: Pollen joins your Wi-Fi by itself, and the PDA dials up over IR to get online through it.
- Files: plug Pollen into a computer and it shows up as a USB drive. Files you put in `outbox` can be beamed to the PDA, and whatever the PDA beams lands in `inbox`.
- Flash drives: Pollen can read a USB stick instead and beam files from it.
- BBS: a terminal app on the PDA can dial a BBS from Pollen's phone book.
- TLS offload: Pollen does TLS for a PDA app that's too slow to do it itself, like pMail.
- Web proxy: Pollen fetches today's web pages, HTTPS included, and turns them into plain HTML the PDA's browser can show.
- Web pages: settings and files from the PDA's browser or from your phone.

It has a small OLED screen, a rotary encoder and a few buttons, and runs the IrDA side itself, so the PDA needs nothing extra.

The screens on this page are drawn on a computer by the same code the device uses.

## Parts

- ESP32-S3 dev board with native USB (built on an N16R8, two USB-C ports)
- MikroE IrDA 3 Click (MIKROE-2871): Vishay TFDU4101 transceiver and Microchip MCP2122 encoder
- SSD1306 0.96" OLED (I2C)
- Clickable rotary encoder and four push buttons
- LiPo battery with a charge/boost board and a power switch
- Female to female jumper wires
- USB OTG adapter, only for flash drives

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

A bar along the top shows Wi-Fi signal, the IR link (waves while data is moving), a call to the internet or a BBS, who has the USB drive and the time. Each button's job on the current screen is shown in its corner. A corner with no label does nothing there.

- Encoder: turn to move through a list, press to pick.
- Top left: back to the home screen (back a step on the Wi-Fi and beam screens).
- Top right: the outbox, or the inbox from the outbox.
- Bottom left: settings.
- Bottom right: stop a beam or hang up a call. Press the encoder to confirm, anything else backs out.

### Home

Turn the encoder on the home screen to change page. The dots at the bottom show which one.

| Now | Network | Storage |
|---|---|---|
| ![Now page](docs/img/home-clock.png) | ![Network page](docs/img/home-network.png) | ![Storage page](docs/img/home-storage.png) |

- Now: a big clock, the date and the Wi-Fi network and address. While a file is beaming either way it shows the file, a progress bar, the speed and the time left. During a call it shows the PDA's name (or the BBS), how long it's been online, bytes in and out and a graph of the last minute.
- Network: a QR code of Pollen's web pages for your phone, with the address and pollen.local beside it.
- Storage: free space, how many files are in the inbox and outbox, and who has the drive. In Flash drive mode it shows the stick's free space instead, and pressing the encoder opens the stick.

Press the encoder on any home page for the inbox. When something happens, like "Got memo.txt", "Sent Vexed.prc" or "Wi-Fi connected", a note pops up for 3 seconds. Any button or turn closes it and does nothing else.

### Beaming

![Beam to, with two PDAs found](docs/img/beam-to.png)

Press top right for the outbox and pick a file. Pollen looks for PDAs in front of it. If there's only one it beams to it straight away. Otherwise it lists them by name to pick from. When two PDAs share a name, the end of each one's IR address is shown beside it.

### Settings

![The settings groups](docs/img/settings.png)

Settings are in groups:

| Group | Settings |
|---|---|
| Wi-Fi | Network, Web password, Forget Wi-Fi |
| Dial-up | Phone book, TLS offload, Unsecured TLS1, Web proxy, Pictures (off, grey, colour), Picture width (160, 320), Page size (16, 30, 60 KB), Wikipedia mode |
| Paired devices | Pair a device, then the paired devices |
| Files | Open inbox, Save beams to, USB mode, Format storage |
| Screen | Contrast (low, medium, high), Screensaver, Saver after (30 s to 5 min), Screen off (1 to 10 min, or never), LED |
| Clock | Time zone, Date & time |
| About | version, build date, MAC address, memory and IR frames |

### Typing

Turn the encoder to a character and press to add it. Bottom left deletes. Bottom right changes between lower case, upper case, digits and symbols, and the next set is shown in the corner. Top right is done and top left cancels.

### Screensaver

| Pollen | Waves |
|---|---|
| ![Pollen screensaver](docs/img/saver-pollen.png) | ![Waves screensaver](docs/img/saver-waves.png) |

After a minute with nothing pressed a screensaver comes on. Pick it in Settings > Screen > Screensaver and how long it waits in Saver after.

- Pollen: drifting grains with the time now and then.
- Clock: the time bouncing around.
- Waves: rings from an IR icon with the time under it.
- Off.

A call or an unread file shows as a small icon in it. The screen goes off after 2 minutes with nothing pressed. If that's sooner than the saver, the saver is skipped. Either way the first press only brings the screen back as it was. A beam or a call coming in wakes it too.

To see every screen on a computer, `make -C firmware/s3/preview` draws them to PNG files with the same code the device uses (needs libpng).

## Status light

The RGB LED on GPIO 48 is a calm status light, dim on purpose. Settings > Screen > LED is Off, Dim (the default) or Normal.

- Slow blue pulse: a beam is running, either way. When it ends, one green flash if it worked or one red flash if it failed.
- Steady amber: a call is up (PPP or BBS), with a brief brighter flicker when data moves.
- Short green blink every 3 seconds: a file arrived. It stops when you use the encoder or a button.
- Short red blink every 5 seconds: a saved Wi-Fi network has been down for over 30 seconds. Not shown while you're scanning or joining on the screen.
- While the screensaver runs, a very dim glow drifting from amber to green to blue over about a minute, with a soft pulse when a grain lands on the Pollen saver.
- Otherwise off.

The blinks only show while the screen is off or the saver is on. Between 23:00 and 07:00 local time (once the clock is set) the LED stays off.

## USB drive

![The inbox](docs/img/inbox.png)

Plug the S3's own USB port (the one wired to GPIO 19 and 20, not the CH343 one) into a computer and Pollen shows up as a USB drive. Whatever a PDA beams to Pollen lands in `inbox`. Put files you want to beam to a PDA in `outbox`.

Pollen and the computer take turns with the drive. While Pollen receives or sends a beam, or runs a console command that reads files, the drive goes away from the computer for a moment. It comes back a second after, with any new file in `inbox`. If the computer is still copying a file when a beam starts, Pollen waits for it to finish, up to 10 seconds.

If the drive isn't formatted, the computer can format it, or type `format yes` on the console. Settings > Files > Format storage does the same on Pollen.

## Flash drives

![A USB stick's files on Pollen's screen](docs/img/flash-drive.png)

The same USB port can read a USB stick instead. Settings > Files > USB mode is Computer (the USB drive above, the default) or Drive. It changes on a restart, which Pollen offers to do. On the console it's `usbmode computer` or `usbmode drive`, then restart. In Drive mode the computer can't see Pollen's storage.

- Sticks formatted FAT32 or exFAT (FAT16 works too). Plug it in or pull it out at any time. A beam from it that's cut off just fails.
- Press the encoder on the Storage page to look through the stick. Pick a file to beam it to a PDA or copy it to the outbox.
- Pressing the encoder on a file in the inbox copies it to `Pollen/inbox` on the stick.
- Settings > Files > Save beams to: Pollen or Drive. With Drive, files a PDA beams land in `Pollen/inbox` on the stick, or in Pollen's own inbox when no stick is in.
- `send /usb/some/file.prc` on the console beams a file from the stick.
- Only sticks with an MBR partition table and 512 byte sectors work. Files over 4 GB aren't handled.

The port only gives the stick power once the USB-OTG pads on the bottom of the board are bridged with solder. Leave the IN-OUT pads on the top open. Without the bridge Pollen just shows no flash drive. You also need a USB OTG adapter for the stick.

## Internet

Pollen joins your Wi-Fi and the PDA dials up to it over IR, as if it were a modem. PPP runs between the PDA and Pollen, and Pollen passes the PDA's traffic out through Wi-Fi. Plain HTTP pages work. HTTPS sites mostly don't, as old browsers can't do today's TLS, but the web proxy below can fetch them for the PDA.

### Wi-Fi

![The Wi-Fi network list](docs/img/wifi-list.png)

Go to Settings > Wi-Fi > Network. It scans and lists the networks, strongest first, with `*` for one that needs a password, `>` for the saved one and the signal as bars.

1. Pick one and type its password, or pick Other... for a hidden network and type its name (leave the password empty if it's open).
2. Pollen shows "Connecting to" the network, then its address, or why it couldn't join: wrong password, network not found, or no answer in 20 seconds.
3. Press to try again.

A new network is only saved once it works. If it doesn't, Pollen goes back to the one it had.

Or set it on the console (the CH343 port, 115200 baud, lines end in Enter):

```
wifi MyNetwork secret123
wifi "My Home Network" "pass word"
wifi CafeWiFi ""
```

Put quotes around a name or password with spaces, and use `""` for an open network. Pollen saves it and joins it again after a restart. `wifi` on its own shows the state, address and signal. `wifi off` forgets the network. The password is never shown on the console.

### Clock

Pollen sets its clock from the internet once it's on Wi-Fi, so beamed files get the right date. Pick your time zone in Settings > Clock > Time zone. The list has the Canadian and US zones, UTC, the UK, Central and Eastern Europe, India, China, Japan, Sydney and New Zealand, with a tick on the one in use. The default is UTC. For anywhere else, use `tz` on the console with a POSIX TZ string, e.g. `tz EST5EDT,M3.2.0,M11.1.0` for Toronto, and the list shows it as Custom.

Without Wi-Fi, set the clock in Settings > Clock > Date & time. Turn the encoder to change the highlighted field, press for the next one and press Done to set it, in your time zone. Back leaves it as it was. The internet time replaces it once Wi-Fi connects.

### On the Palm

1. Prefs > Connection: make a new connection "Via IrCOMM to Modem" on Palm OS 3.5, or use the built-in "IR to Phone" on 4.x and later. "IR to a PC/Handheld" works too, and so does Windows CE "Direct Connection" over IR.
2. Prefs > Network: service PPP, that connection, any phone number, any user name and password. Under Details, Query DNS on and IP Address automatic.
3. Tap Connect.

The PDA gets 192.168.250.2, with Pollen at 192.168.250.1 and the Wi-Fi network's DNS server (or 1.1.1.1). If Pollen isn't on Wi-Fi the call still connects, and the internet comes once Wi-Fi does. `net` on the console shows the call and its byte counts.

### BBS

![The phone book on Pollen's screen](docs/img/phone-book.png)

A terminal app on the PDA (a Telnet or terminal app that dials through the IR modem) can call a BBS. Put the BBSes you want in `phonebook.txt` at the top of the drive, one a line:

```
# NUMBER HOST[:PORT] [raw] NAME
5551000 bbs.example.com:23 Example BBS
5552000 example.org:2323 raw Another BBS
strict off
```

Dial a number from the phone book (`ATDT5551000`) and Pollen connects to that BBS over Telnet. CONNECT comes once it's through, and BUSY or NO CARRIER if it isn't.

- Dashes and spaces in numbers don't matter.
- The port is 23 if you leave it out.
- `raw` is for hosts that don't speak Telnet.
- Any other number goes to the internet as above, so your network settings keep working. With `strict on`, numbers that aren't in the phone book get NO CARRIER instead.
- Lines starting with `#` are left alone.

To call a host that isn't in the phone book, dial it: `ATDT bbs.example.com:23` (anything with a letter or a colon). `+++` then `ATH` hangs up, and the BBS hanging up gives NO CARRIER.

Pollen keeps a copy of the phone book and reads the file again each time it takes the drive back from the computer. A change made on the computer counts from the next beam, `ls` or listing, and dialling never takes the drive.

If there's no `phonebook.txt`, Pollen writes one with examples after a format or when you first use `phone` on the console. On the console:

- `phone` lists the entries.
- `phone add 5551000 bbs.example.com:23 Example BBS` adds or replaces one.
- `phone del 5551000` takes it out.
- `phone strict on` or `off` sets strict.

Settings > Dial-up > Phone book shows the list on Pollen's screen. While you're on a BBS the status screen shows its name.

## TLS offload

Pollen can do TLS for a PDA app that's too slow to do it itself, like pMail on the AlphaSmart Dana reading Gmail. It's off by default. Turn it on in Settings > Dial-up > TLS offload, on the Status web page or with `tls on` on the console. On port 4443 the link between the PDA and Pollen isn't encrypted, so passwords the app sends cross the IR link in the clear. Port 4444 is the secure version, below.

While the PDA is dialled in, the app opens a plain TCP connection to 192.168.250.1 port 4443 and sends one line, within 10 seconds and at most 300 bytes:

```
TLS1 imap.gmail.com 993
```

`TLS1` is case-sensitive. Pollen connects to that host and port with TLS, checks the certificate against its built-in list and its clock, and answers `OK` or `ERR <code> <text>` and closes. After `OK` the bytes go straight through both ways. A clean close on one side closes the other with a FIN, and an error with a reset.

| Error | Meaning |
|---|---|
| OFF | turned off |
| BUSY | all sessions in use |
| BADREQ | bad request |
| DNS | name not found |
| CONNECT | couldn't connect |
| TIMEOUT | no answer |
| CLOCK | clock not set |
| CERT | certificate check failed |
| TLS | other handshake failure |
| NOWIFI | no Wi-Fi |

Pollen only listens on the dial-up link, never on Wi-Fi. A session closes after 30 minutes with nothing sent.

### Secure IR link

![A new device's key, shown once](docs/img/pair-key.png)

On port 4444 the same requests go inside TLS 1.3 with a key shared between Pollen and the PDA (PSK, TLS_CHACHA20_POLY1305_SHA256, X25519, no certificates).

1. Choose Settings > Paired devices > Pair a device.
2. Pollen makes a name like `dana-1` and a key, and shows the key once as 26 letters and digits until you press a button.
3. Type the name and key into the app.

Up to 8 devices can be paired. Settings > Paired devices, the Status web page and `devices` on the console list them, and remove them (`devices rm NAME`). The web page and `devices mv NAME NEW` rename them. The key is never shown again. To get a new one, remove the device and pair it again. An unknown name or wrong key is refused and logged as "unknown device NAME".

Pollen hands out session tickets, good for 7 days, so the app can reconnect quickly with fresh keys. They're kept in memory only, so after a restart, or once any device is paired, removed or renamed, the app does one full handshake again.

Once a device is paired, plain requests on port 4443 get `ERR OFF`. To allow them again, turn on Settings > Dial-up > Unsecured TLS1, the button on the Status web page or `tls plain on`. With no devices paired, 4443 works as before.

At most 3 sessions run at once across both ports, and once a device is paired 4443 leaves one of them for 4444. When all 3 are in use, 4444 closes new connections without a TLS handshake. The handshake on 4444 has to finish within 30 seconds.

## Web pages from old browsers

Pollen can fetch web pages for the PDA's browser, HTTPS included, and turn them into plain old HTML in Windows-1252 that Blazer, Xiino and the like can show. Scripts, styles and anything else the PDA can't use are left out. Long pages come in parts with Previous and Next links at the bottom.

It's off by default. Turn it on in Settings > Dial-up > Web proxy, on the Status web page or with `proxy on` on the console. Then, while the PDA is dialled in, either:

- set the browser's HTTP proxy to 192.168.250.1, port 8080, and browse as usual, or
- open http://192.168.250.1/go for a box to type an address or search. Links on the pages it shows come back through `/go`.

The proxy and `/go` only answer the PDA on the dial-up link, never Wi-Fi. An `http://` address is tried over HTTPS first, then plain HTTP if the site has no HTTPS.

Settings, on the device under Dial-up, on the Status web page or on the console:

| Setting | Values | Console |
|---|---|---|
| Pictures | off, grey (16 greys, the default), colour (216 web colours) | `proxy pictures off\|grey\|colour` |
| Picture width | 160 (the default) or 320 pixels | `proxy width 160\|320` |
| Page size | 16, 30 (the default) or 60 KB a part | `proxy page 16\|30\|60` |
| Wikipedia mode | on (the default) or off | `proxy wiki on\|off` |

Pictures come as small GIFs. JPEG, PNG and GIF work; progressive JPEGs, WebP and SVG don't show. With pictures off, each one shows as its description in brackets, a link you can follow to see it. `proxy` on its own shows the fetches, bytes in and out and the last error.

What you type into a page, passwords included, crosses the IR link unencrypted, as with TLS offload on port 4443.

### Wikipedia

With Wikipedia mode on, Pollen doesn't fetch Wikipedia's own pages, which are far too big for a PDA. It asks Wikipedia's API for only the text and makes small pages of its own:

- www.wikipedia.org is a page with a search box, a choice of language, and links to Today, Random and History.
- Today, at xx.wikipedia.org or its main page, has the article of the day, the most read articles, the news and On this day.
- Search lists titles with a line from each. A title that matches goes straight to the article.
- An article's first page has its picture (with pictures on), the infobox as short lines, the opening text and a list of its sections. Each section is a page of its own with links to the ones either side, and sections with nothing in them, like References, are left out.
- Each page ends with Full version, which gets that section as Wikipedia shows it, with navigation boxes, references and the like taken out, for when Pollen's own page gets something wrong. Other languages lists the article in other languages.
- Save: Palm Doc downloads the whole article as a `.pdb` for a Doc reader such as CSpotRun or TealDoc, with a bookmark for each section, and Save: Text as a `.txt` for Windows CE. A copy also goes in the outbox, so you can beam it after you hang up. If the computer has the drive at the time, there's no copy. Articles are cut at 512 KB of text.
- History lists the last 50 articles you opened.

An article costs one request to Wikipedia, two with pictures on, and moving between its sections costs none. If Wikipedia asks Pollen to slow down, the PDA gets a page saying how long to wait. Turn the mode off to get Wikipedia's pages through the normal filter.

## Web pages

| Status, on a computer | Files, at Palm size |
|---|---|
| ![The Status page](docs/img/web-status.png) | ![The Files page](docs/img/web-files.png) |

Pollen has a few plain web pages, made to work in old Palm browsers (Blazer, Xiino, Eudora Web) as well as on a phone or computer.

- From the PDA while it's dialled in: http://192.168.250.1, no password.
- From Wi-Fi: http://pollen.local (or Pollen's address, shown by `wifi`), user `pollen` and the web password.

Wi-Fi can't use the pages until a web password is set, 4 to 64 characters. Set it on Pollen's screen in Settings > Wi-Fi > Web password, on the console with `webpass PASSWORD` or on the Password page from the PDA. `webpass off` turns it off, and `webpass` says if one is set.

- Status: time, Wi-Fi, the call, the IR link, who has the drive, free space and the last thing that happened. TLS offload, Unsecured TLS1, the web proxy settings with a link to `/go` and the paired devices are here too.
- Wi-Fi: scan, pick a network or type one, and join. As on the screen, a new network is only saved once it works. Reload the page to see how it went. Forget the saved one.
- Time: type a POSIX TZ string or pick a common one.
- Phone: the phone book. Add, replace or delete an entry, and set strict on or off.
- Files: the inbox and outbox with size and date. Tap a name to download it, Delete to delete it (it asks first), or upload a file to the outbox, up to the free space. A name that's taken gets `-1` and so on. In Drive mode the flash drive is listed too. Tap a folder to open it, a name to download it, or To outbox to copy it to the outbox.
- Password: set or turn off the web password.

The file pages take the drive from the computer like a beam does and give it back after. If the computer is writing to it for more than a few seconds the page says to try again.

`make -C firmware/s3/preview web` writes every page to PNG files with headless Chromium.

## Building

Needs ESP-IDF 5.5. From `firmware/s3`:

```
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

Flash through the board's USB-UART port (CH343 on the N16R8), not the S3's own USB port.

The IrDA stack in `firmware/irda` is plain C with no ESP-IDF calls. Its tests run on Linux with `make -C firmware/irda/test`.

## Status

Work in progress. On a Palm T|X so far: beaming both ways at up to 115200, the USB drive, beaming from a flash drive, dial-up to the internet, and the screen, buttons and status light. The secure IR link for pMail is on the device but not yet tried with a PDA.

## Credits

The BBS phone book and the settings pages you open from the PDA are ideas from [RetroModem](https://github.com/BjornB2/retromodem). The web proxy is an idea from [RetroWEB](https://github.com/BjornB2/retroweb), and its Wikipedia mode borrows ideas from [WikiReader](https://github.com/nsh07/WikiReader).

## Licence

GPLv3. See [LICENSE](LICENSE).

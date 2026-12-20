# Get online

[Back to the README](../README.md)

[Wi-Fi](#wi-fi) · [Clock](#clock) · [On the PDA](#on-the-pda) · [BBS](#bbs)

Pollen joins your Wi-Fi and the PDA dials up to it over IR, as if it were a modem. PPP runs between the PDA and Pollen, and Pollen passes the PDA's traffic out through Wi-Fi. Plain HTTP pages work. HTTPS sites mostly don't, as old browsers can't do today's TLS, but the [web proxy](web.md) can fetch them for the PDA.

## Wi-Fi

<img src="img/wifi-list.png" alt="The Wi-Fi network list">

Go to **Settings > Wi-Fi > Network**. It scans and lists the networks, strongest first, with `*` for one that needs a password, `>` for the saved one and the signal as bars.

1. Pick one and type its password, or pick **Other...** for a hidden network and type its name (leave the password empty if it's open).
2. Pollen shows "Connecting to" the network, then its address, or why it couldn't join: wrong password, network not found, or no answer in 20 seconds.
3. Press to try again.

A new network is only saved once it works. If it doesn't, Pollen goes back to the one it had.

Or set it on the [console](console.md):

```
wifi MyNetwork secret123
wifi "My Home Network" "pass word"
wifi CafeWiFi ""
```

Put quotes around a name or password with spaces, and use `""` for an open network. Pollen saves it and joins it again after a restart. `wifi` on its own shows the state, address and signal. `wifi off` forgets the network. The password is never shown on the console.

## Clock

Pollen sets its clock from the internet once it's on Wi-Fi, so beamed files get the right date. Pick your time zone in **Settings > Clock > Time zone**. The list has the Canadian and US zones, UTC, the UK, Central and Eastern Europe, India, China, Japan, Sydney and New Zealand, with a tick on the one in use. The default is UTC. For anywhere else, use `tz` on the console with a POSIX TZ string, e.g. `tz EST5EDT,M3.2.0,M11.1.0` for Toronto, and the list shows it as Custom.

Without Wi-Fi, set the clock in **Settings > Clock > Date & time**. Turn the encoder to change the highlighted field, press for the next one and press **Done** to set it, in your time zone. **Back** leaves it as it was. The internet time replaces it once Wi-Fi connects.

## On the PDA

1. **Prefs > Connection**: make a new connection "Via IrCOMM to Modem" on Palm OS 3.5, or use the built-in "IR to Phone" on 4.x and later. "IR to a PC/Handheld" works too, and so does Windows CE "Direct Connection" over IR.
2. **Prefs > Network**: service PPP, that connection, any phone number, any user name and password. Under **Details**, Query DNS on and IP Address automatic.
3. Tap **Connect**.

The PDA gets 192.168.250.2, with Pollen at 192.168.250.1 and the Wi-Fi network's DNS server (or 1.1.1.1). If Pollen isn't on Wi-Fi the call still connects, and the internet comes once Wi-Fi does. `net` on the console shows the call and its byte counts.

## BBS

<img src="img/phone-book.png" alt="The phone book on Pollen's screen">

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

If there's no `phonebook.txt`, Pollen writes one with examples after a format or when you first use `phone` on the console. The `phone` commands are in the [console reference](console.md).

**Settings > Dial-up > Phone book** shows the list on Pollen's screen. While you're on a BBS the status screen shows its name.

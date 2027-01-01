# Use Pollen

[Back to the README](../README.md)

[Screen and buttons](#screen-and-buttons) · [Home](#home) · [Beaming](#beaming) · [Settings](#settings) · [Typing](#typing) · [Screensaver](#screensaver) · [Status light](#status-light) · [USB drive](#usb-drive) · [Flash drives](#flash-drives)

## Screen and buttons

A bar along the top shows Wi-Fi signal, the IR link (waves while data is moving), a call to the internet or a BBS, who has the USB drive and the time. Each button's job on the current screen is shown in its corner. A corner with no label does nothing there.

| Control | What it does |
| --- | --- |
| Encoder | Turn to move through a list, press to pick |
| Top left | Back to the home screen (back a step on the Wi-Fi and beam screens) |
| Top right | The outbox, or the inbox from the outbox |
| Bottom left | Settings |
| Bottom right | Stop a beam, hang up a call or take the IR back from a computer that has claimed it. Press the encoder to confirm, anything else backs out |

## Home

Turn the encoder on the home screen to change page. The dots at the bottom show which one.

| Now | Network | Storage |
| --- | --- | --- |
| <img src="img/home-clock.png" alt="Now page"> | <img src="img/home-network.png" alt="Network page"> | <img src="img/home-storage.png" alt="Storage page"> |

- **Now**: a big clock, the date and the Wi-Fi network and address. While a file is beaming either way it shows the file, a progress bar, the speed and the time left. During a call it shows the PDA's name (or the BBS), how long it's been online, bytes in and out and a graph of the last minute.
- **Network**: a QR code of Pollen's [web pages](web.md#settings-pages) for your phone, with the address and pollen.local beside it.
- **Storage**: free space, how many files are in the inbox and outbox, and who has the drive. In Flash drive mode it shows the stick's free space instead, and pressing the encoder opens the stick.

Press the encoder on any home page for the inbox. When something happens, like "Got memo.txt", "Sent Vexed.prc" or "Wi-Fi connected", a note pops up for 3 seconds. Any button or turn closes it and does nothing else.

## Beaming

<img src="img/beam-to.png" alt="Beam to, with two PDAs found">

Press top right for the outbox and pick a file. Pollen looks for PDAs in front of it. If there's only one it beams to it straight away. Otherwise it lists them by name to pick from. When two PDAs share a name, the end of each one's IR address is shown beside it.

If a beam at 115200 loses a lot of data early on, Pollen stops and sends the whole file again at 57600.

Any link above 57600 that has more than 15% of Pollen's frames sent again, beamed or dialled in, puts that PDA on a list, and while it's there Pollen offers it 57600 at most, both ways. It stays on the list for 30 minutes from its last connection, or until Pollen restarts. Some PDAs, like the CLIE TG50, take a new IR address now and then, so a PDA with the same name and hints counts as the same one. A dial-up call that gets lossy early on is hung up straight away, so the PDA dials again at 57600; one that gets lossy later keeps going, and the next one is slower. A sync handed to the computer is never hung up. A file with 0 bytes isn't sent; if the computer has just copied it there, give it a few seconds and try again.

## Settings

<img src="img/settings.png" alt="The settings groups">

| Group | Settings |
| --- | --- |
| Wi-Fi | Network, Web password, IR host on Wi-Fi, IR key (with the certificate fingerprint, see [Connecting](ir-host.md#connecting)), Forget Wi-Fi |
| Dial-up | Phone book, TLS offload, Unsecured TLS1, Web proxy, Pictures (off, grey, colour), Picture width (160, 320), Page size (16, 30, 60 KB), Wikipedia mode |
| Paired devices | Pair a device, then the paired devices |
| Files | Open inbox, Save beams to, USB mode, Format storage |
| Screen | Contrast (low, medium, high), Screensaver, Saver after (30 s to 5 min), Screen off (1 to 10 min, or never), LED |
| Clock | Time zone, Date & time |
| About | version, build date, MAC address, memory and IR frames |

## Typing

Turn the encoder to a character and press to add it. Bottom left deletes. Bottom right changes between lower case, upper case, digits and symbols, and the next set is shown in the corner. Top right is done and top left cancels.

## Screensaver

| Pollen | Waves |
| --- | --- |
| <img src="img/saver-pollen.png" alt="Pollen screensaver"> | <img src="img/saver-waves.png" alt="Waves screensaver"> |

After a minute with nothing pressed a screensaver comes on. Pick it in **Settings > Screen > Screensaver** and how long it waits in **Saver after**.

- **Pollen**: drifting grains with the time now and then.
- **Clock**: the time bouncing around.
- **Waves**: rings from an IR icon with the time under it.
- **Off**.

A call or an unread file shows as a small icon in it. The screen goes off after 2 minutes with nothing pressed. If that's sooner than the saver, the saver is skipped. Either way the first press only brings the screen back as it was. A beam or a call coming in wakes it too.

## Status light

The RGB LED on GPIO 48 is a calm status light, dim on purpose. **Settings > Screen > LED** is Off, Dim (the default) or Normal.

| Light | Meaning |
| --- | --- |
| Slow blue pulse | A beam is running, either way. When it ends, one green flash if it worked or one red flash if it failed |
| Steady amber | A call is up (PPP or BBS), with a brief brighter flicker when data moves |
| Short green blink every 3 seconds | A file arrived. It stops when you use the encoder or a button |
| Short red blink every 5 seconds | A saved Wi-Fi network has been down for over 30 seconds. Not shown while you're scanning or joining on the screen |
| Very dim glow drifting from amber to green to blue over about a minute | The screensaver is on, with a soft pulse when a grain lands on the Pollen saver |
| Off | Nothing else going on |

The blinks only show while the screen is off or the saver is on. Between 23:00 and 07:00 local time (once the clock is set) the LED stays off.

## USB drive

<img src="img/inbox.png" alt="The inbox">

Plug the S3's own USB port (the one wired to GPIO 19 and 20, not the CH343 one) into a computer and Pollen shows up as a USB drive. Whatever a PDA beams to Pollen lands in `inbox`. Put files you want to beam to a PDA in `outbox`.

Pollen and the computer take turns with the drive. While Pollen receives or sends a beam, or runs a console command that reads files, the drive goes away from the computer for a moment. It comes back a second after, with any new file in `inbox`. If the computer is still copying a file when a beam starts, Pollen waits for it to finish, up to 10 seconds.

If the drive isn't formatted, the computer can format it, or type `format yes` on the [console](console.md). **Settings > Files > Format storage** does the same on Pollen.

## Flash drives

<img src="img/flash-drive.png" alt="A USB stick's files on Pollen's screen">

The same USB port can read a USB stick instead. **Settings > Files > USB mode** is Computer (the USB drive above, the default) or Drive. It changes on a restart, which Pollen offers to do. On the console it's `usbmode computer` or `usbmode drive`, then restart. In Drive mode the computer can't see Pollen's storage.

- Sticks formatted FAT32 or exFAT (FAT16 works too). Plug it in or pull it out at any time. A beam from it that's cut off just fails.
- Press the encoder on the Storage page to look through the stick. Pick a file to beam it to a PDA or copy it to the outbox.
- Pressing the encoder on a file in the inbox copies it to `Pollen/inbox` on the stick.
- **Settings > Files > Save beams to**: Pollen or Drive. With Drive, files a PDA beams land in `Pollen/inbox` on the stick, or in Pollen's own inbox when no stick is in.
- `send /usb/some/file.prc` on the console beams a file from the stick.
- Only sticks with an MBR partition table and 512 byte sectors work. Files over 4 GB aren't handled.

The port only gives the stick power once the USB-OTG pads on the bottom of the board are bridged with solder. Leave the IN-OUT pads on the top open. Without the bridge Pollen just shows no flash drive. You also need a USB OTG adapter for the stick.

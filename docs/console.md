# Console commands

[Back to the README](../README.md)

The console is on the board's CH343 USB port at 115200 baud. Lines end in Enter. Any line it doesn't know lists the commands.

| Command | What it does | More |
| --- | --- | --- |
| `wifi` | Shows the Wi-Fi state, address and signal | [Wi-Fi](internet.md#wi-fi) |
| `wifi SSID PASSWORD` | Saves a network and joins it. Quote names or passwords with spaces, `""` for an open network | [Wi-Fi](internet.md#wi-fi) |
| `wifi off` | Forgets the network | |
| `tz [TZ]` | Shows or sets the time zone as a POSIX TZ string | [Clock](internet.md#clock) |
| `net` | Shows the dial-up call and its byte counts | [On the PDA](internet.md#on-the-pda) |
| `ls` | Lists the inbox and outbox | |
| `send PATH [ADDR]` | Beams a file, like `send /usb/some/file.prc` from a flash drive. ADDR is a PDA's 8 hex digit IR address | [Flash drives](device.md#flash-drives) |
| `cancel` | Stops a beam | |
| `format yes` | Formats Pollen's storage | [USB drive](device.md#usb-drive) |
| `usb` | Shows the USB port's state, or the flash drive's in Drive mode | |
| `usbmode computer` or `drive` | Sets the USB mode, from the next restart | [Flash drives](device.md#flash-drives) |
| `irspeed [9600\|19200\|38400\|57600\|115200]` | Shows or sets the fastest IR speed Pollen offers, from the next connection, and lists the PDAs capped at 57600 for losing data, with their names. A PDA that loses data at 115200 may do better slower | [Beaming](device.md#beaming) |
| `irhost` | Shows the IR host link: whether its USB serial port is open, the session, who has the IR, message counts, the sync link with its byte counts and the link on Wi-Fi | [IR host protocol](ir-host.md) |
| `irhost wifi on` or `off` | Turns the IR host link on Wi-Fi on or off. The first time on, Pollen makes its certificate and IR key | [Connecting](ir-host.md#connecting) |
| `irhost key` | Shows the IR key and the certificate's SHA-256 fingerprint | |
| `irhost key new` | Makes a new IR key and ends any session on Wi-Fi | |
| `phone` | Lists the phone book | [BBS](internet.md#bbs) |
| `phone add NUMBER HOST[:PORT] NAME` | Adds or replaces an entry, like `phone add 5551000 bbs.example.com:23 Example BBS` | |
| `phone del NUMBER` | Takes an entry out | |
| `phone strict on` or `off` | Sets strict | |
| `webpass [PASSWORD \| off]` | Sets the web password, turns it off, or says if one is set | [Settings pages](web.md#settings-pages) |
| `tls on` or `off` | Turns TLS offload on or off | [TLS offload](tls-offload.md) |
| `tls plain on` or `off` | Allows plain requests on port 4443 once a device is paired | [Secure IR link](tls-offload.md#secure-ir-link) |
| `devices` | Lists paired devices | [Secure IR link](tls-offload.md#secure-ir-link) |
| `devices rm NAME` | Removes a paired device | |
| `devices mv NAME NEW` | Renames a paired device | |
| `proxy` | Shows the web proxy's fetches, bytes in and out and the last error | [Web proxy](web.md#web-proxy) |
| `proxy on` or `off` | Turns the web proxy on or off | |
| `proxy pictures off\|grey\|colour` | Picture colours | |
| `proxy width 160\|320` | Picture width | |
| `proxy page 16\|30\|60` | Page size in KB | |
| `proxy wiki on\|off` | Wikipedia mode | [Wikipedia](web.md#wikipedia) |

Passwords on `wifi` and `webpass` lines are never shown on the console.

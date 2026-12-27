# IR host protocol

[Back to the README](../README.md)

A computer can use Pollen's IR port over USB or Wi-Fi, for syncing a real PDA (Frondly) or for giving an emulated PDA a real IR link (Frond). This is version 1. It's a draft until the firmware is built and the examples below are recorded from it.

[Connecting](#connecting) · [Messages](#messages) · [Control](#control) · [Raw mode](#raw-mode) · [Sync mode](#sync-mode) · [Examples](#examples)

## Connecting

Pollen's own USB port (the one that's the USB drive) also shows up as a serial port, CDC ACM, in Computer mode. No driver is needed on Linux, Windows 10 or later and macOS. The baud and line settings of the port are ignored.

Opening the port (DTR on) starts a session and closing it (DTR off) or unplugging ends it, along with any claim. One session at a time.

Pollen sends each message whole or not at all. A host that reads none of Pollen's bytes for 5 s has its session ended, as if it closed the port: over USB Pollen ignores the port until DTR goes off and on again, and on Wi-Fi it closes the connection.

On Wi-Fi the same messages go over TLS on TCP port 14239. It's off by default: turn it on in **Settings > Wi-Fi > IR host on Wi-Fi** on Pollen, on the Status web page or with `irhost wifi on` on the [console](console.md). Pollen only listens while it's on and Wi-Fi is up, and only on the Wi-Fi side, never on the PDA's dial-up link.

- **TLS:** 1.2 only, with ECDHE-ECDSA-AES128-GCM-SHA256 or ECDHE-ECDSA-AES256-GCM-SHA384. No client certificate.
- **Certificate:** an EC P-256 key and a self-signed certificate (CN "Pollen IR host") that Pollen makes the first time the setting is turned on and keeps from then on. Its dates mean nothing, so the host checks the SHA-256 fingerprint of the DER certificate instead of a chain. Pollen shows it as 32 hex pairs in capitals with colons, as `openssl x509 -fingerprint -sha256` prints them, on the Status page and with `irhost key`, and as 4 lines of hex in groups of 4 in **Settings > Wi-Fi > IR key**. Compare it with case and separators ignored.
- **IR key:** 8 characters from `23456789ABCDEFGHJKMNPQRSTUVWXYZ` (no 0, 1, I, L or O), made at random with the certificate. It's shown in **Settings > Wi-Fi > IR key**, on the Status page from Wi-Fi (behind the web password, never to the PDA) and with `irhost key`. Letters match in either case. It's separate from the web password, so it gives no access to settings. `irhost key new` or New IR key on the Status page makes a new one and ends any session on Wi-Fi.
- **KEY first:** inside TLS the host's first message must be KEY with the IR key, within 10 s of the handshake. Pollen answers KEY_OK, then the session goes on as over USB, starting with HELLO. A wrong key gets ERR 1 about type 05 ("wrong key"), a bad KEY ERR 1 about 05 ("bad KEY"), anything else first ERR 1 about its type, or 00 for a bad start byte ("KEY first"), and no KEY in 10 s ERR 1 about 00 ("KEY first"). Then Pollen closes the connection.
- **Wrong keys:** each address gets 5 failed tries a minute (a wrong or missing KEY, or a handshake that fails). The fifth locks it out for a minute, and a connection from it meanwhile is closed straight away. The right key clears its count.
- **One session:** while a host is connected, another connection is closed straight away, before the TLS handshake. Closing the connection ends the session and any claim, like DTR off. A USB session and a Wi-Fi session can both be open, but only one of them holds the IR (REFUSED holder 2 or 3 names the other).
- **Dead hosts:** TCP keepalive drops a host that's gone quiet without closing after about a minute.

Sync mode is fine over Wi-Fi. Raw mode works the same way but its timing over Wi-Fi hasn't been measured, so use USB for it until it has.

## Messages

Every message is:

| Bytes | What |
| --- | --- |
| 1 | `0xB7` |
| 1 | type |
| 2 | payload length, at most 4096 |
| length | payload |

Numbers are little-endian. Times are microseconds since Pollen started, as u64. A baud is a u32 in bit/s. Text is a u8 length and that many bytes, no zero at the end.

Bytes on the IR port are always 8N1. The host starts every session with HELLO (on Wi-Fi, KEY first). If Pollen gets a bad start byte or length it sends ERR and skips bytes until a `0xB7` that starts a valid HELLO.

## Control

| Type | Name | From | Payload |
| --- | --- | --- | --- |
| 05 | KEY | host | text, the IR key (Wi-Fi only, before HELLO) |
| 86 | KEY_OK | Pollen | none |
| 01 | HELLO | host | u16 version (1) |
| 81 | CAPS | Pollen | u16 version, u8 bauds, u16 tx_queue, u16 echo_guard_us, u8 modes, text firmware version |
| 02 | CLAIM | host | u8 mode, u8 flags |
| 82 | CLAIMED | Pollen | u8 mode, u32 data_window |
| 83 | REFUSED | Pollen | u8 mode held, u8 holder, text reason |
| 03 | RELEASE | host | none |
| 84 | RELEASED | Pollen | u8 reason |
| 04 | PING | host | u32 cookie |
| 85 | PONG | Pollen | u32 cookie, u64 time |
| FE | ERR | Pollen | u8 code, u8 type it's about, text |

- **bauds:** bit 0 9600, 1 19200, 2 38400, 3 57600, 4 115200. Pollen's IR hardware is SIR only.
- **tx_queue:** how many TX bytes Pollen can hold that haven't gone out yet, at least 8192.
- **echo_guard_us:** how long after a TX ends Pollen still ignores what it hears (see [Raw mode](#raw-mode)).
- **modes:** bit 0 raw, 1 Palm sync, 2 CE sync.
- **CLAIM mode:** 1 raw, 2 Palm sync, 3 CE sync. Flag bit 0 (force) takes the IR from Pollen while it's only listening. A claim never takes a link or call that's up.
- **CLAIMED data_window:** in sync modes, how many DATA bytes the host may send before waiting for CREDIT. 0 in raw mode.
- **REFUSED holder:** 1 Pollen's own link or call, 2 another USB session, 3 a TCP session.
- **RELEASED reason:** 0 the host asked, 1 the port closed, 2 no message from the host for 30 s, 3 Pollen took it back (cancelled on the device, or a PDA linked before a raw claim could start). It can come without a RELEASE.
- **Keeping a claim:** any valid message from the host keeps it for another 30 s, so send PING every 10 s when there's nothing else. PONG gives Pollen's time, for measuring round trips.
- **ERR code:** 1 bad message, 2 unsupported baud, 3 not claimed or the wrong mode, 4 busy, 5 too long, 6 unsupported version.

## Raw mode

Pollen stops its own IrDA stack and passes the bytes on the IR port both ways, at the speed the host sets. The host does all of IrLAP and above, BOFs, escapes and CRC included.

| Type | Name | From | Payload |
| --- | --- | --- | --- |
| 10 | TX | host | u32 seq, u32 baud, u8 flags, bytes |
| 90 | TX_DONE | Pollen | u32 seq, u64 end time, u8 status |
| 11 | SET_RX | host | u32 baud |
| 91 | RX_SET | Pollen | u32 baud, u64 time |
| 92 | RX | Pollen | u32 baud, u8 flags, u64 start time, u64 end time, u8 errors, bytes |

After CLAIMED the speed is 9600 until the host changes it.

- **A burst can come in pieces** both ways, so neither side waits for a whole frame. Flag bit 0 means more of the same burst follows. A TX burst's pieces share one seq.
- **TX** sends the bytes exactly as given, starting with the first piece. If the baud differs from the current one Pollen changes speed first. TX bursts queued one after another go out in order with no gap added, up to tx_queue bytes. If no next piece comes within 100 ms the burst ends there.
- **TX_DONE** comes once per burst, when its last bit has left the LED. Status 0 sent, 1 refused for an unsupported baud (with ERR 2, never the nearest speed), 2 cut short because the next piece was late, 3 refused because tx_queue was full. Nothing is ever dropped without one.
- **SET_RX** changes the speed once any TX still queued or going out has finished, and RX_SET says when.
- **RX** passes on every byte heard, bad ones included. A piece is sent after 64 bytes or 5 ms. The last piece of a burst comes at an `0xC1` byte or after 4 byte times of quiet (at least 1 ms). Only the last piece has the end time, the others have 0. Error bits: 0 framing error, 1 overflow (bytes were lost), 2 echo dropped.
- Pollen's own echo is dropped by ignoring the receiver from the start of a TX burst until its last piece has finished plus echo_guard_us, kept at 100 µs or less.

## Sync mode

Pollen keeps running IrLAP (as secondary), IrLMP, Tiny TP and IrCOMM, and hands the IrCOMM bytes to the host. Without a claim Pollen works as it does now: a PDA's IrCOMM link is Pollen's modem, or its direct PPP.

How a new IrCOMM link is routed by its first bytes:

| Starts with | No claim | Palm sync claimed | CE sync claimed |
| --- | --- | --- | --- |
| `BE EF ED` (Palm SLP) | ignored, as now | host | ignored, as now |
| `CLIENT` | Pollen answers CLIENTSERVER and runs PPP | Pollen, as now | host, which answers CLIENTSERVER itself |
| `AT` | Pollen's modem | Pollen's modem | Pollen's modem |
| `0x7E` (PPP) | Pollen's PPP | Pollen's PPP | Pollen's PPP |
| anything else | Pollen's modem | Pollen's modem | Pollen's modem |

Only the first bytes of a new connection count. Pollen holds bytes while they still match the claimed mode's start, so `AT`, `0x7E` and anything else go to the modem at once. If the bytes stop matching, or nothing more comes for 250 ms, the modem gets all of them in order.

| Type | Name | From | Payload |
| --- | --- | --- | --- |
| A2 | LINK_UP | Pollen | u8 kind, u32 peer address, u8 hints length + hints, text peer name |
| A3 | LINK_DOWN | Pollen | u8 reason |
| 20 | DATA | host | bytes |
| A0 | DATA | Pollen | bytes |
| 21 | CREDIT | host | u32 bytes |
| A1 | CREDIT | Pollen | u32 bytes |
| 22 | LINE | host | u8 lines, u32 rate |
| A4 | LINE | Pollen | u8 lines, u32 rate |

- **LINK_UP kind:** 1 Palm, 2 CE. A LINE with the PDA's lines follows, then the first DATA, which starts with the bytes Pollen read while deciding, like `BE EF ED ...` or `CLIENT`.
- **LINK_DOWN reason:** 0 the PDA closed it, 1 the link was lost, 2 released. The claim stays, ready for the next link. After RELEASE (or 30 s of silence) during a link, LINK_DOWN 2 comes just before RELEASED, and Pollen closes IrCOMM and then the link, unless the PDA opens something else on it within half a second. A new CLAIM while a link is up does the same, with LINK_DOWN 2 before CLAIMED.
- **CREDIT:** each side may send only as many DATA bytes as the other has allowed. Pollen starts with data_window from CLAIMED (4096) and the host starts with 4096 implied. Bytes an earlier claim left in Pollen's buffer toward the PDA are dropped, so the whole window is free by the next LINK_UP. Pollen sends CREDIT as its buffer toward the PDA drains, once 1024 bytes are free again or it's empty. When the host has no credit left Pollen stops reading from the PDA, which then waits, and nothing is dropped.
- **DATA from the host** with no link up gets ERR 3, and past Pollen's window ERR 4. Either way it's dropped and doesn't use the window.
- **LINE from the host:** bit 0 DTR, bit 1 RTS. Pollen shows them to the PDA as a null modem cable would: DTR as DSR and CD, RTS as CTS. Both count as on until the host's first LINE, so a host that never sends LINE is fine; one that turns RTS off may stop a PDA that waits for CTS. A rate other than 0 is sent to the PDA as an IrCOMM data rate parameter, during a link only, and not on 3-wire raw IrCOMM, which has no parameters.
- **LINE from Pollen:** bit 0 DSR, 1 CTS, 2 CD, 3 RI, the PDA's lines as the host's end of a null modem cable sees them: its DTR as DSR and CD, its RTS as CTS, and RI never. Then the rate the PDA set, or 0. It comes after LINK_UP and whenever the PDA changes one.

## Examples

These are from the firmware's host tests (`firmware/irda/test/fixtures/irhost`), which replay them byte for byte. `>` is from the host, `<` from Pollen. The firmware version in CAPS is `fa94d38` here.

HELLO, version 1, and CAPS: all SIR speeds, tx_queue 32768, echo_guard_us 100, modes raw, Palm sync and CE sync:

```
> B7 01 02 00 01 00
< B7 81 10 00 01 00 1F 00 80 64 00 07 07 66 61 39 34 64 33 38
```

CLAIM Palm sync with no flags, CLAIMED with data_window 4096, then RELEASE and RELEASED because the host asked:

```
> B7 02 02 00 02 00
< B7 82 05 00 02 00 10 00 00
> B7 03 00 00
< B7 84 01 00 00
```

CLAIM raw without force while Pollen is listening, REFUSED with holder 1 (Pollen) and the reason "Pollen is listening, claim with force":

```
> B7 02 02 00 01 00
< B7 83 28 00 00 01 25 50 6F 6C 6C 65 6E 20 69 73 20 6C 69 73 74 65 6E 69 6E 67 2C 20 63 6C 61 69 6D 20 77 69 74 68 20 66 6F 72 63 65
```

CLAIM Palm sync while a PDA has a link up, REFUSED with holder 1 and "Pollen has a link or call up":

```
> B7 02 02 00 02 00
< B7 83 1F 00 00 01 1C 50 6F 6C 6C 65 6E 20 68 61 73 20 61 20 6C 69 6E 6B 20 6F 72 20 63 61 6C 6C 20 75 70
```

PING with cookie 0x12345678, and PONG with Pollen's time, 1234567 µs:

```
> B7 04 04 00 78 56 34 12
< B7 85 0C 00 78 56 34 12 87 D6 12 00 00 00 00 00
```

PING before HELLO, ERR 1 about type 04 ("HELLO first"):

```
> B7 04 04 00 01 00 00 00
< B7 FE 0E 00 01 04 0B 48 45 4C 4C 4F 20 66 69 72 73 74
```

Stray bytes (`AT` and a CR) then HELLO: one ERR 1 about type 00 ("bad start byte"), the bytes up to the HELLO skipped, then CAPS:

```
> 41 54 0D B7 01 02 00 01 00
< B7 FE 11 00 01 00 0E 62 61 64 20 73 74 61 72 74 20 62 79 74 65
< B7 81 10 00 01 00 1F 00 80 64 00 07 07 66 61 39 34 64 33 38
```

HELLO version 2, ERR 6 ("version 1 only"):

```
> B7 01 02 00 02 00
< B7 FE 11 00 06 01 0E 76 65 72 73 69 6F 6E 20 31 20 6F 6E 6C 79
```

TX of one 9600 burst in one piece, seq 1, bytes `C0 FF 3F C1`:

```
> B7 10 0D 00 01 00 00 00 80 25 00 00 00 C0 FF 3F C1
```

Raw mode (`raw-claim.hex`), after HELLO and CAPS. CLAIM raw with force, CLAIMED with data_window 0, at 9600. SET_RX 115200 at 1000 µs gives RX_SET at once. TX seq 1 at 115200 comes in two pieces, `C0 FF 3F 01` with more at 2000 µs and `02 03 C1` at 2100 µs; the first goes out at once and the second follows with no gap, and TX_DONE says the last bit left at 2616 µs. The PDA's 8-byte answer ends at 5000 µs: one RX from 4312 µs with the end time, sent at the `C1`. A 70-byte frame ending at 20000 µs comes as 64 bytes with more and no end time, then the last 6 with it. Then RELEASE:

```
> B7 02 02 00 01 01
< B7 82 05 00 01 00 00 00 00
> B7 11 04 00 00 C2 01 00
< B7 91 0C 00 00 C2 01 00 E8 03 00 00 00 00 00 00
> B7 10 0D 00 01 00 00 00 00 C2 01 00 01 C0 FF 3F 01
> B7 10 0C 00 01 00 00 00 00 C2 01 00 00 02 03 C1
< B7 90 0D 00 01 00 00 00 38 0A 00 00 00 00 00 00 00
< B7 92 1E 00 00 C2 01 00 00 D8 10 00 00 00 00 00 00 88 13 00 00 00 00 00 00 00 C0 01 73 80 10 02 FF C1
< B7 92 56 00 00 C2 01 00 01 9C 36 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 C0 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E 1F 20 21 22 23 24 25 26 27 28 29 2A 2B 2C 2D 2E 2F 30 31 32 33 34 35 36 37 38 39 3A 3B 3C 3D 3E
< B7 92 1C 00 00 C2 01 00 00 1C 4C 00 00 00 00 00 00 20 4E 00 00 00 00 00 00 00 3F 40 41 42 43 C1
> B7 03 00 00
< B7 84 01 00 00
```

Raw mode's refusals (`raw-errors.hex`), after HELLO and CAPS. CLAIM raw without force is REFUSED with holder 1; with force it's CLAIMED. TX seq 2 at 12345 bit/s gets ERR 2 and TX_DONE status 1 at once, with nothing sent. TX seq 3 at 9600 is a piece with more at 2000 µs and no more pieces: TX_DONE status 2 at 102105 µs, 100 ms on plus one bit time. Then, with tx_queue made 64 bytes in the test so the example stays short, seq 4 and 5 of 60 bytes each fit (seq 4 goes straight to the UART) and seq 6 of 20 bytes doesn't: TX_DONE 4 when it has left, TX_DONE 6 with status 3 once seq 5 has gone to the UART, then TX_DONE 5:

```
> B7 02 02 00 01 00
< B7 83 28 00 00 01 25 50 6F 6C 6C 65 6E 20 69 73 20 6C 69 73 74 65 6E 69 6E 67 2C 20 63 6C 61 69 6D 20 77 69 74 68 20 66 6F 72 63 65
> B7 02 02 00 01 01
< B7 82 05 00 01 00 00 00 00
> B7 10 0A 00 02 00 00 00 39 30 00 00 00 C0
< B7 FE 13 00 02 10 10 75 6E 73 75 70 70 6F 72 74 65 64 20 62 61 75 64
< B7 90 0D 00 02 00 00 00 E8 03 00 00 00 00 00 00 01
> B7 10 0B 00 03 00 00 00 80 25 00 00 01 C0 FF
< B7 90 0D 00 03 00 00 00 D9 8E 01 00 00 00 00 00 02
> B7 10 45 00 04 00 00 00 80 25 00 00 00 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E 1F 20 21 22 23 24 25 26 27 28 29 2A 2B 2C 2D 2E 2F 30 31 32 33 34 35 36 37 38 39 3A 3B
> B7 10 45 00 05 00 00 00 80 25 00 00 00 00 01 02 03 04 05 06 07 08 09 0A 0B 0C 0D 0E 0F 10 11 12 13 14 15 16 17 18 19 1A 1B 1C 1D 1E 1F 20 21 22 23 24 25 26 27 28 29 2A 2B 2C 2D 2E 2F 30 31 32 33 34 35 36 37 38 39 3A 3B
> B7 10 1D 00 06 00 00 00 80 25 00 00 00 EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE EE
< B7 90 0D 00 04 00 00 00 6D 88 05 00 00 00 00 00 00
< B7 90 0D 00 06 00 00 00 04 88 05 00 00 00 00 00 03
< B7 90 0D 00 05 00 00 00 90 7C 06 00 00 00 00 00 00
```

A Palm sync start (`palm-sync.hex`), after HELLO and CAPS. CLAIM Palm sync, CLAIMED with data_window 4096. The PDA (address A1A2A3A4, hints 82 20, name "TX") links, opens IrCOMM with DTR and RTS on, and sends an SLP packet with a CMP wakeup: LINK_UP, LINE with DSR, CTS and CD and no rate, then DATA starting `BE EF ED`. The host gives 4096 more bytes of credit and sends a 16-byte PADP ack, and once that has gone to the PDA Pollen gives the 16 bytes back with CREDIT. The PDA closes IrCOMM, LINK_DOWN 0, and the host releases:

```
> B7 02 02 00 02 00
< B7 82 05 00 02 00 10 00 00
< B7 A2 0B 00 01 A4 A3 A2 A1 02 82 20 02 54 58
< B7 A4 05 00 07 00 00 00 00
< B7 A0 1A 00 BE EF ED 03 03 02 00 0E FF AF 01 C0 00 0A 01 00 01 01 00 00 00 00 00 00 19 35
> B7 21 04 00 00 10 00 00
> B7 20 10 00 BE EF ED 03 03 02 00 04 FF A5 02 C0 00 0A 1A 85
< B7 A1 04 00 10 00 00 00
< B7 A3 01 00 00
> B7 03 00 00
< B7 84 01 00 00
```

A CE sync start (`ce-sync.hex`), after HELLO and CAPS. CLAIM CE sync, CLAIMED. The PDA sends `CLIENT`, which Pollen doesn't answer: LINK_UP, LINE, DATA `CLIENT`. The host answers `CLIENTSERVER` and gets the 12 bytes back as CREDIT, then the PDA's PPP comes as DATA. RELEASE during the link gives LINK_DOWN 2, then RELEASED:

```
> B7 02 02 00 03 00
< B7 82 05 00 03 00 10 00 00
< B7 A2 0B 00 02 A4 A3 A2 A1 02 82 20 02 54 58
< B7 A4 05 00 07 00 00 00 00
< B7 A0 06 00 43 4C 49 45 4E 54
> B7 20 0C 00 43 4C 49 45 4E 54 53 45 52 56 45 52
< B7 A1 04 00 0C 00 00 00
< B7 A0 0A 00 7E FF 7D 23 C0 21 7D 21 7D 21
> B7 03 00 00
< B7 A3 01 00 02
< B7 84 01 00 00
```

On Wi-Fi, inside TLS (`tcp-key.hex`, IR key `K7QW3RMX`). KEY and KEY_OK, then HELLO and CAPS as over USB:

```
> B7 05 09 00 08 4B 37 51 57 33 52 4D 58
< B7 86 00 00
> B7 01 02 00 01 00
< B7 81 10 00 01 00 1F 00 80 64 00 07 07 66 61 39 34 64 33 38
```

On a new connection, a wrong key (`K7QW3RMA`), ERR 1 about type 05 ("wrong key"), and Pollen closes:

```
> B7 05 09 00 08 4B 37 51 57 33 52 4D 41
< B7 FE 0C 00 01 05 09 77 72 6F 6E 67 20 6B 65 79
```

On another, HELLO before KEY, ERR 1 about type 01 ("KEY first"), and Pollen closes:

```
> B7 01 02 00 01 00
< B7 FE 0C 00 01 01 09 4B 45 59 20 66 69 72 73 74
```

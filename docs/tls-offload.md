# TLS offload

[Back to the README](../README.md)

Pollen can do TLS for a PDA app that's too slow to do it itself, like pMail on the AlphaSmart Dana reading Gmail. It's off by default. Turn it on in **Settings > Dial-up > TLS offload**, on the Status web page or with `tls on` on the [console](console.md). On port 4443 the link between the PDA and Pollen isn't encrypted, so passwords the app sends cross the IR link in the clear. Port 4444 is the [secure version](#secure-ir-link).

## Requests

While the PDA is dialled in, the app opens a plain TCP connection to 192.168.250.1 port 4443 and sends one line, within 10 seconds and at most 300 bytes:

```
TLS1 imap.gmail.com 993
```

`TLS1` is case-sensitive. Pollen connects to that host and port with TLS, checks the certificate against its built-in list and its clock, and answers `OK` or `ERR <code> <text>` and closes. After `OK` the bytes go straight through both ways. A clean close on one side closes the other with a FIN, and an error with a reset.

| Error | Meaning |
| --- | --- |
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

## Secure IR link

<img src="img/pair-key.png" alt="A new device's key, shown once">

On port 4444 the same requests go inside TLS 1.3 with a key shared between Pollen and the PDA (PSK, TLS_CHACHA20_POLY1305_SHA256, X25519, no certificates).

1. Choose **Settings > Paired devices > Pair a device**.
2. Pollen makes a name like `dana-1` and a key, and shows the key once as 26 letters and digits until you press a button.
3. Type the name and key into the app.

Up to 8 devices can be paired. **Settings > Paired devices**, the Status web page and `devices` on the console list them, and remove them (`devices rm NAME`). The web page and `devices mv NAME NEW` rename them. The key is never shown again. To get a new one, remove the device and pair it again. An unknown name or wrong key is refused and logged as "unknown device NAME".

Pollen hands out session tickets, good for 7 days, so the app can reconnect quickly with fresh keys. They're kept in memory only, so after a restart, or once any device is paired, removed or renamed, the app does one full handshake again.

Once a device is paired, plain requests on port 4443 get `ERR OFF`. To allow them again, turn on **Settings > Dial-up > Unsecured TLS1**, the button on the Status web page or `tls plain on`. With no devices paired, 4443 works as before.

At most 3 sessions run at once across both ports, and once a device is paired 4443 leaves one of them for 4444. When all 3 are in use, 4444 closes new connections without a TLS handshake. The handshake on 4444 has to finish within 30 seconds.

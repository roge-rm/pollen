# Web proxy and settings pages

[Back to the README](../README.md)

[Web proxy](#web-proxy) · [Wikipedia](#wikipedia) · [Settings pages](#settings-pages)

## Web proxy

Pollen can fetch web pages for the PDA's browser, HTTPS included, and turn them into plain old HTML in Windows-1252 that Blazer, Xiino and the like can show. Scripts, styles and anything else the PDA can't use are left out. Long pages come in parts with Previous and Next links at the bottom.

It's off by default. Turn it on in **Settings > Dial-up > Web proxy**, on the Status web page or with `proxy on` on the [console](console.md). Then, while the PDA is [dialled in](internet.md#on-the-pda), either:

- set the browser's HTTP proxy to 192.168.250.1, port 8080, and browse as usual, or
- open http://192.168.250.1/go for a box to type an address or search. Links on the pages it shows come back through `/go`.

The proxy and `/go` only answer the PDA on the dial-up link, never Wi-Fi. An `http://` address is tried over HTTPS first, then plain HTTP if the site has no HTTPS.

Settings, on the device under **Dial-up**, on the Status web page or on the console:

| Setting | Values | Console |
| --- | --- | --- |
| Pictures | off, grey (16 greys, the default), colour (216 web colours) | `proxy pictures off\|grey\|colour` |
| Picture width | 160 (the default) or 320 pixels | `proxy width 160\|320` |
| Page size | 16, 30 (the default) or 60 KB a part | `proxy page 16\|30\|60` |
| Wikipedia mode | on (the default) or off | `proxy wiki on\|off` |

Pictures come as small GIFs. JPEG, PNG and GIF work; progressive JPEGs, WebP and SVG don't show. With pictures off, each one shows as its description in brackets, a link you can follow to see it. `proxy` on its own shows the fetches, bytes in and out and the last error.

A browser that does its own work, like pElinks, can send the header `X-Pollen: raw` with a request to get the page untouched: no filter, no parts, no Wikipedia mode and no change of charset. Its Accept-Encoding goes on to the site, so it gets gzip if it asked for it. Redirects all go back to the browser to follow. Pollen still does the HTTPS.

What you type into a page, passwords included, crosses the IR link unencrypted, as with [TLS offload](tls-offload.md) on port 4443.

## Wikipedia

With Wikipedia mode on, Pollen doesn't fetch Wikipedia's own pages, which are far too big for a PDA. It asks Wikipedia's API for only the text and makes small pages of its own:

- www.wikipedia.org is a page with a search box, a choice of language, and links to Today, Random and History.
- **Today**, at xx.wikipedia.org or its main page, has the article of the day, the most read articles, the news and On this day.
- **Search** lists titles with a line from each. A title that matches goes straight to the article.
- An article's first page has its picture (with pictures on), the infobox as short lines, the opening text and a list of its sections. Each section is a page of its own with links to the ones either side, and sections with nothing in them, like References, are left out.
- Each page ends with **Full version**, which gets that section as Wikipedia shows it, with navigation boxes, references and the like taken out, for when Pollen's own page gets something wrong. **Other languages** lists the article in other languages.
- **Save: Palm Doc** downloads the whole article as a `.pdb` for a Doc reader such as CSpotRun or TealDoc, with a bookmark for each section, and **Save: Text** as a `.txt` for Windows CE. A copy also goes in the outbox, so you can beam it after you hang up. If the computer has the drive at the time, there's no copy. Articles are cut at 512 KB of text.
- **History** lists the last 50 articles you opened.

An article costs one request to Wikipedia, two with pictures on, and moving between its sections costs none. If Wikipedia asks Pollen to slow down, the PDA gets a page saying how long to wait. Turn the mode off to get Wikipedia's pages through the normal filter.

## Settings pages

| Status, on a computer | Files, at Palm size |
| --- | --- |
| <img src="img/web-status.png" alt="The Status page"> | <img src="img/web-files.png" alt="The Files page"> |

Pollen has a few plain web pages, made to work in old Palm browsers (Blazer, Xiino, Eudora Web) as well as on a phone or computer.

- From the PDA while it's dialled in: http://192.168.250.1, no password.
- From Wi-Fi: http://pollen.local (or Pollen's address, shown by `wifi`), user `pollen` and the web password.

Wi-Fi can't use the pages until a web password is set, 4 to 64 characters. Set it on Pollen's screen in **Settings > Wi-Fi > Web password**, on the console with `webpass PASSWORD` or on the Password page from the PDA. `webpass off` turns it off, and `webpass` says if one is set.

| Page | What's on it |
| --- | --- |
| Status | Time, Wi-Fi, the call, the IR link, who has the drive, free space and the last thing that happened. TLS offload, Unsecured TLS1, the web proxy settings with a link to `/go`, IR host on Wi-Fi (with its address, IR key and certificate fingerprint, and New IR key, only from Wi-Fi) and the paired devices are here too |
| Wi-Fi | Scan, pick a network or type one, and join. As on the screen, a new network is only saved once it works. Reload the page to see how it went. Forget the saved one |
| Time | Type a POSIX TZ string or pick a common one |
| Phone | The phone book. Add, replace or delete an entry, and set strict on or off |
| Files | The inbox and outbox with size and date. Tap a name to download it, Delete to delete it (it asks first), or upload a file to the outbox, up to the free space. A name that's taken gets `-1` and so on. In Drive mode the flash drive is listed too. Tap a folder to open it, a name to download it, or To outbox to copy it to the outbox |
| Password | Set or turn off the web password |

The file pages take the drive from the computer like a beam does and give it back after. If the computer is writing to it for more than a few seconds the page says to try again.

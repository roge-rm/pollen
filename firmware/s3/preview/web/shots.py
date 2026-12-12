# Screenshots the web preview pages with headless Chromium and makes contact
# sheets. Usage: python3 -I shots.py HTML_DIR OUT_DIR
import os
import shutil
import subprocess
import sys

from PIL import Image, ImageDraw

html_dir, out_dir = os.path.abspath(sys.argv[1]), sys.argv[2]
build = os.path.dirname(html_dir)
profile = os.path.join(build, "chromium-profile")
os.makedirs(out_dir, exist_ok=True)
for f in os.listdir(out_dir):
    if f.endswith(".png"):
        os.remove(os.path.join(out_dir, f))

pages = sorted(f[:-5] for f in os.listdir(html_dir) if f.endswith(".html") and not f.endswith("-nocss.html"))

# name, width, scale, dark, without the stylesheet
modes = [
    ("phone", 390, 2, False, False),
    ("phone-dark", 390, 2, True, False),
    ("desktop", 1280, 1, False, False),
    ("desktop-dark", 1280, 1, True, False),
    ("palm320", 320, 1, False, False),
    ("nocss", 320, 1, False, True),
]


def shoot(page, mode):
    name, width, scale, dark, nocss = mode
    src = os.path.join(html_dir, page + ("-nocss" if nocss else "") + ".html")
    png = os.path.join(out_dir, f"{page}-{name}.png")
    args = ["/usr/bin/chromium", "--headless", "--disable-gpu", "--hide-scrollbars", "--no-first-run",
            f"--user-data-dir={profile}", f"--force-device-scale-factor={scale}",
            f"--window-size={width},3000", f"--screenshot={png}", "file://" + src]
    if dark:
        args.insert(1, "--force-dark-mode")
        args.insert(1, "--blink-settings=preferredColorScheme=0")
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
    trim(png)
    return png


def trim(png):
    # Cuts the empty page colour off the bottom.
    im = Image.open(png).convert("RGB")
    w, h = im.size
    bg = im.getpixel((w - 1, h - 1))
    px = im.load()
    y = h - 1
    while y > 0 and all(px[x, y] == bg for x in range(0, w, 3)):
        y -= 1
    im.crop((0, 0, w, min(h, y + 24))).save(png)


def sheet(pngs, path, col_w):
    ims = [Image.open(p) for p in pngs]
    ims = [im.resize((col_w, max(1, im.height * col_w // im.width))) for im in ims]
    cols = min(5, len(ims))
    rows = (len(ims) + cols - 1) // cols
    row_h = []
    for r in range(rows):
        row_h.append(max(im.height for im in ims[r * cols:(r + 1) * cols]) + 26)
    out = Image.new("RGB", (cols * (col_w + 12) + 12, sum(row_h) + 12), (128, 128, 128))
    d = ImageDraw.Draw(out)
    y = 12
    for r in range(rows):
        for c, im in enumerate(ims[r * cols:(r + 1) * cols]):
            x = 12 + c * (col_w + 12)
            d.text((x, y), os.path.basename(pngs[r * cols + c])[:-4], fill=(255, 255, 255))
            out.paste(im, (x, y + 14))
        y += row_h[r]
    out.save(path)


done = {}
for mode in modes:
    done[mode[0]] = [shoot(p, mode) for p in pages]
shutil.rmtree(profile, ignore_errors=True)

for mode in modes:
    sheet(done[mode[0]], os.path.join(out_dir, f"sheet-{mode[0]}.png"), 640 if mode[0].startswith("desktop") else 320)
main = ["status", "wifi", "phone", "files-drive", "pass"]
sheet([os.path.join(out_dir, f"{p}-{m}.png") for m in ("phone", "phone-dark", "palm320", "nocss") for p in main],
      os.path.join(out_dir, "sheet.png"), 320)
print(f"{sum(len(v) for v in done.values())} screenshots in {out_dir}")

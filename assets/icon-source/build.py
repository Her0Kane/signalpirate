"""Build the SignalPirate icon set.

  python build.py                 -> SVGs, PNGs, .ico for every concept + preview.html
  python build.py jolly-patch     -> only that concept

Rendering uses headless Microsoft Edge (ships with Windows 11), no Python packages needed.
"""
import os
import struct
import subprocess
import sys
import tempfile
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from concepts import CONCEPTS

ROOT = Path(__file__).resolve().parent
EDGE = r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe"
ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
SMALL_MAX = 32          # sizes <= this use the simplified artwork
PNG_SIZES = [16, 24, 32, 48, 64, 128, 256, 512, 1024]
PROFILE_BASE = Path(tempfile.gettempdir()) / "signalpirate-edge-profile"


def edge_screenshot(target: Path, out: Path, w: int, h: int):
    out.parent.mkdir(parents=True, exist_ok=True)
    if out.exists():
        out.unlink()
    subprocess.run(
        [EDGE, "--headless=new", "--disable-gpu", "--no-first-run", "--no-default-browser-check",
         f"--user-data-dir={PROFILE_BASE / str(threading.get_ident())}", "--hide-scrollbars", "--force-device-scale-factor=1",
         "--default-background-color=00000000", f"--window-size={w},{h}",
         f"--screenshot={out}", target.as_uri()],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=60)
    if not out.exists():
        raise RuntimeError(f"Edge did not write {out}")


def render_svg(svg: Path, size: int, out: Path):
    """Rasterise an SVG at exactly size x size, transparent background."""
    wrapper = Path(tempfile.gettempdir()) / f"sp_wrap_{os.getpid()}_{threading.get_ident()}.html"
    wrapper.write_text(
        '<!DOCTYPE html><html><head><style>html,body{margin:0;background:transparent;overflow:hidden}'
        # explicit px size: headless Edge enforces a minimum viewport width, so 100vw is unreliable
        f'img{{position:absolute;left:0;top:0;display:block;width:{size}px;height:{size}px}}</style></head>'
        f'<body><img src="{svg.as_uri()}"></body></html>', encoding="utf-8")
    edge_screenshot(wrapper, out, size, size)


def png_to_rgba(data: bytes):
    """Minimal decoder for the 8-bit RGBA, non-interlaced PNGs Edge writes."""
    import zlib
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat = 8, b""
    while pos < len(data):
        ln, typ = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + ln]
        if typ == b"IHDR":
            w, h, depth, ctype, _, _, interlace = struct.unpack(">IIBBBBB", body)
            assert depth == 8 and ctype == 6 and interlace == 0, "expected RGBA8 PNG"
        elif typ == b"IDAT":
            idat += body
        pos += 12 + ln
    raw, bpp, stride = zlib.decompress(idat), 4, w * 4
    rows, prev, i = [], bytearray(stride), 0
    for _ in range(h):
        f, line = raw[i], bytearray(raw[i + 1:i + 1 + stride])
        i += 1 + stride
        for x in range(stride):
            a = line[x - bpp] if x >= bpp else 0
            b = prev[x]
            c = prev[x - bpp] if x >= bpp else 0
            if f == 1:
                line[x] = (line[x] + a) & 255
            elif f == 2:
                line[x] = (line[x] + b) & 255
            elif f == 3:
                line[x] = (line[x] + ((a + b) >> 1)) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[x] = (line[x] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(bytes(line))
        prev = line
    return w, h, rows


def png_to_dib(data: bytes) -> bytes:
    """32-bit BGRA DIB icon entry (classic format every Windows API reads)."""
    w, h, rows = png_to_rgba(data)
    hdr = struct.pack("<IiiHHIIiiII", 40, w, h * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for row in reversed(rows):                      # bottom-up
        for x in range(0, len(row), 4):
            r, g, b, a = row[x:x + 4]
            pixels += bytes((b, g, r, a))
    mask_stride = ((w + 31) // 32) * 4              # AND mask, unused with alpha
    return hdr + bytes(pixels) + bytes(mask_stride * h)


def write_ico(pngs: dict, out: Path):
    """Multi-resolution .ico: BMP entries up to 128 px, PNG-compressed 256 px."""
    sizes = sorted(pngs)
    blobs = [pngs[s].read_bytes() if s >= 256 else png_to_dib(pngs[s].read_bytes()) for s in sizes]
    header = struct.pack("<HHH", 0, 1, len(sizes))
    offset = 6 + 16 * len(sizes)
    entries = b""
    for s, blob in zip(sizes, blobs):
        dim = 0 if s >= 256 else s
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(blob), offset)
        offset += len(blob)
    out.write_bytes(header + entries + b"".join(blobs))


def build(name: str):
    fn = CONCEPTS[name]
    svg_dir, png_dir, ico_dir = ROOT / "svg", ROOT / "png" / name, ROOT / "ico"
    for d in (svg_dir, png_dir, ico_dir):
        d.mkdir(parents=True, exist_ok=True)
    big = svg_dir / f"{name}.svg"
    small = svg_dir / f"{name}-small.svg"
    big.write_text(fn(small=False), encoding="utf-8")
    small.write_text(fn(small=True), encoding="utf-8")
    rendered = {s: png_dir / f"{name}-{s}.png" for s in sorted(set(ICO_SIZES + PNG_SIZES))}
    with ThreadPoolExecutor(max_workers=6) as pool:
        list(pool.map(lambda s: render_svg(small if s <= SMALL_MAX else big, s, rendered[s]), rendered))
    print(f"  {name}: {len(rendered)} PNGs")
    write_ico({s: rendered[s] for s in ICO_SIZES}, ico_dir / f"{name}.ico")
    print(f"  -> ico/{name}.ico")


PREVIEW_CSS = """
body{margin:0;padding:28px 32px;background:#15181e;color:#dfe5ee;font:14px/1.4 'Segoe UI',sans-serif;width:1236px}
h1{font-size:22px;margin:0 0 4px} p.sub{margin:0 0 22px;color:#8d97a6}
.row{display:flex;gap:28px;align-items:center;background:#1e232c;border:1px solid #2b323d;border-radius:14px;padding:18px 22px;margin-bottom:16px}
.name{width:150px} .name b{display:block;font-size:16px} .name span{color:#8d97a6;font-size:12px}
.big{width:220px;height:220px}
.sizes{display:flex;gap:16px;align-items:flex-end}
.s{display:flex;flex-direction:column;align-items:center;gap:6px;color:#8d97a6;font-size:11px}
.zoom img{image-rendering:pixelated}
.strip{display:flex;flex-direction:column;gap:8px}
.bar{display:flex;align-items:center;gap:10px;padding:6px 10px;border-radius:8px}
.bar.dark{background:#202020}.bar.light{background:#eef0f3;color:#222}
.bar img{width:24px;height:24px}
"""


def preview(names):
    rows = ""
    labels = {
        "jolly-patch": ("Jolly Patch", "Skull over crossed patch cables"),
        "signal-flag": ("Signal Flag", "Jack plug flying a level-meter flag"),
        "hook-jack": ("Hook Jack", "A jack plug bent into a pirate hook"),
    }
    for n in names:
        t, d = labels.get(n, (n, ""))
        p = f"png/{n}/{n}"
        sizes = "".join(
            f'<div class="s"><img src="{p}-{s}.png" width="{s}" height="{s}">{s}</div>' for s in (64, 48, 32, 24, 16))
        zoom = "".join(
            f'<div class="s zoom"><img src="{p}-{s}.png" width="{s * 4}" height="{s * 4}">{s}px ×4</div>' for s in (32, 16))
        strip = (f'<div class="strip"><div class="bar dark"><img src="{p}-24.png">SignalPirate</div>'
                 f'<div class="bar light"><img src="{p}-24.png">SignalPirate</div></div>')
        rows += (f'<div class="row"><div class="name"><b>{t}</b><span>{d}</span></div>'
                 f'<img class="big" src="svg/{n}.svg"><div class="sizes">{sizes}</div>'
                 f'<div class="sizes">{zoom}</div>{strip}</div>\n')
    html = (f'<!DOCTYPE html><html><head><meta charset="utf-8"><title>SignalPirate icon concepts</title>'
            f'<style>{PREVIEW_CSS}</style></head><body><h1>SignalPirate — icon concepts</h1>'
            f'<p class="sub">Full size, real pixel sizes, 4× zoom of the 32/16 px renders, and on dark/light title bars.</p>'
            f'{rows}</body></html>')
    out = ROOT / "preview.html"
    out.write_text(html, encoding="utf-8")
    edge_screenshot(out, ROOT / "preview.png", 1300, 120 + 276 * len(names))
    print("  -> preview.html / preview.png")


if __name__ == "__main__":
    names = sys.argv[1:] or list(CONCEPTS)
    for n in names:
        build(n)
    preview(list(CONCEPTS) if not sys.argv[1:] else names)

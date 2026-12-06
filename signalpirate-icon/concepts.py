"""SignalPirate logo concepts, generated as SVG.

Each concept function returns a complete 256x256 SVG document.
`small=True` returns a simplified version tuned for 16-32 px.
Colours are taken from the SignalPirate UI.
"""
import math

# ---- palette (matches the app UI) -------------------------------------------
BG_TOP = "#262f3d"
BG_BOT = "#11151c"
INK = "#0a0d12"          # outlines
DARK = "#151a23"         # sockets, insulators
BONE = "#eef2f7"
BONE_SHADE = "#c3cedb"
BLUE = "#4fc3f7"
BLUE_D = "#1d84c9"
GREEN = "#3ddc84"
GREEN_D = "#169a52"
METAL_L = "#f4f7fa"
METAL_M = "#c4cdd8"
METAL_D = "#7d8a99"


def doc(body, defs=""):
    return f'''<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 256 256" width="256" height="256">
<defs>
  <linearGradient id="bg" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="{BG_TOP}"/>
    <stop offset="1" stop-color="{BG_BOT}"/>
  </linearGradient>
  <linearGradient id="metal" x1="0" y1="0" x2="0" y2="1">
    <stop offset="0" stop-color="{METAL_L}"/>
    <stop offset="0.55" stop-color="{METAL_M}"/>
    <stop offset="1" stop-color="{METAL_D}"/>
  </linearGradient>
  <linearGradient id="metalH" x1="0" y1="0" x2="1" y2="0">
    <stop offset="0" stop-color="{METAL_D}"/>
    <stop offset="0.35" stop-color="{METAL_L}"/>
    <stop offset="1" stop-color="{METAL_D}"/>
  </linearGradient>
  <linearGradient id="bone" gradientUnits="userSpaceOnUse" x1="80" y1="40" x2="180" y2="190">
    <stop offset="0" stop-color="#ffffff"/>
    <stop offset="0.6" stop-color="{BONE}"/>
    <stop offset="1" stop-color="{BONE_SHADE}"/>
  </linearGradient>
  <filter id="glow" x="-1" y="-1" width="3" height="3">
    <feGaussianBlur stdDeviation="4"/>
  </filter>
  {defs}
</defs>
{body}
</svg>
'''


def tile():
    return (
        '<rect x="8" y="8" width="240" height="240" rx="54" fill="url(#bg)"/>\n'
        '<rect x="9.5" y="9.5" width="237" height="237" rx="52.5" fill="none" '
        'stroke="#ffffff" stroke-opacity="0.08" stroke-width="3"/>\n'
    )


# ---- 1/4" TS jack plug, drawn pointing along +x from the cable end -----------
def plug(x, y, angle, color, color_d, scale=1.0, small=False):
    sw = 3.2 if not small else 5
    s = f'<g transform="translate({x:.2f} {y:.2f}) rotate({angle:.2f}) scale({scale})" stroke="{INK}" stroke-width="{sw}" stroke-linejoin="round">\n'
    s += f'  <path d="M0 -7 L11 -10 L11 10 L0 7 Z" fill="{color_d}"/>\n'
    s += f'  <rect x="10" y="-14" width="28" height="28" rx="5.5" fill="{color}"/>\n'
    if not small:
        s += f'  <rect x="13" y="-10.5" width="22" height="5.5" rx="2.75" fill="#ffffff" fill-opacity="0.35" stroke="none"/>\n'
        for gx in (17, 22, 27):
            s += f'  <rect x="{gx}" y="2.5" width="2.4" height="9.5" fill="{color_d}" stroke="none"/>\n'
    s += f'  <rect x="38" y="-9.5" width="6" height="19" rx="1.5" fill="{METAL_D}"/>\n'
    if small:
        s += f'  <path d="M44 -7 H62 C70 -7 76 -3 76 0 C76 3 70 7 62 7 H44 Z" fill="url(#metal)"/>\n'
    else:
        s += f'  <path d="M44 -6.5 H59 V6.5 H44 Z" fill="url(#metal)"/>\n'
        s += f'  <rect x="55.5" y="-6.5" width="3.5" height="13" fill="{DARK}" stroke="none"/>\n'
        s += f'  <path d="M59 -6.5 H63 C70 -6.5 74 -2.5 74 0 C74 2.5 70 6.5 63 6.5 H59 Z" fill="url(#metal)"/>\n'
    s += '</g>\n'
    return s


# ---- Concept 1: Jolly Patch — skull over crossed patch cables -----------------
def skull(small=False):
    """Skull with an eye patch and one glowing 'signal' eye."""
    shapes = [
        '<circle cx="128" cy="98" r="52"/>',
        '<rect x="90" y="116" width="76" height="34" rx="17"/>',
        '<rect x="101" y="126" width="54" height="54" rx="14"/>',
    ]
    ow = 10 if not small else 16
    s = f'<g fill="{INK}" stroke="{INK}" stroke-width="{ow}" stroke-linejoin="round">' + "".join(shapes) + '</g>\n'
    s += '<g fill="url(#bone)">' + "".join(shapes) + '</g>\n'
    # sockets
    if small:
        s += f'<ellipse cx="151" cy="104" rx="18" ry="17" fill="{DARK}"/>\n'
        s += f'<circle cx="151" cy="104" r="8" fill="{BLUE}"/>\n'
    else:
        s += f'<ellipse cx="150" cy="105" rx="16" ry="15" fill="{DARK}"/>\n'
        s += f'<circle cx="150" cy="105" r="9" fill="{BLUE}" opacity="0.7" filter="url(#glow)"/>\n'
        s += f'<circle cx="150" cy="105" r="5.5" fill="{BLUE}"/>\n'
        s += '<circle cx="148" cy="103" r="1.8" fill="#ffffff"/>\n'
    # eye patch + strap, clipped to the head
    strap_w = 7 if not small else 12
    s += '<g clip-path="url(#skullclip)">\n'
    s += f'  <line x1="60" y1="126" x2="196" y2="64" stroke="{DARK}" stroke-width="{strap_w}"/>\n'
    s += '</g>\n'
    if small:
        s += f'<ellipse cx="105" cy="105" rx="22" ry="21" fill="{DARK}"/>\n'
    else:
        s += f'<ellipse cx="106" cy="105" rx="20" ry="19" fill="{DARK}" stroke="{INK}" stroke-width="2"/>\n'
        s += '<path d="M93 98 Q100 90 112 91" fill="none" stroke="#ffffff" stroke-opacity="0.18" stroke-width="3" stroke-linecap="round"/>\n'
    # nose
    if small:
        s += f'<path d="M128 124 L118 142 H138 Z" fill="{DARK}" stroke="{DARK}" stroke-width="3" stroke-linejoin="round"/>\n'
    else:
        s += f'<path d="M128 125 L120 140 Q128 144 136 140 Z" fill="{DARK}" stroke="{DARK}" stroke-width="2" stroke-linejoin="round"/>\n'
    # teeth
    if small:
        for tx in (117, 139):
            s += f'<line x1="{tx}" y1="156" x2="{tx}" y2="174" stroke="{DARK}" stroke-width="7" stroke-linecap="round"/>\n'
    else:
        for tx in (115, 128, 141):
            s += f'<line x1="{tx}" y1="155" x2="{tx}" y2="174" stroke="{DARK}" stroke-width="4" stroke-linecap="round"/>\n'
    return s


SKULL_CLIP = '''<clipPath id="skullclip">
    <circle cx="128" cy="98" r="52"/>
    <rect x="90" y="116" width="76" height="34" rx="17"/>
    <rect x="101" y="126" width="54" height="54" rx="14"/>
  </clipPath>'''


def jolly_patch(small=False):
    cx, cy = 128, 160
    theta = math.radians(33)
    d0 = 44 if not small else 40  # distance from crossing to plug's cable end
    sc = 0.95 if not small else 1.1
    c, sn = math.cos(theta), math.sin(theta)
    cable_w = 13 if not small else 22
    body = tile()
    ends = {}
    for name, (ux, uy) in {"tl": (-c, -sn), "br": (c, sn), "tr": (c, -sn), "bl": (-c, sn)}.items():
        ends[name] = (cx + ux * d0, cy + uy * d0, math.degrees(math.atan2(uy, ux)))
    cables = [("tl", "br", BLUE, BLUE_D), ("tr", "bl", GREEN, GREEN_D)]
    # cable bodies (outline first, then colour) — green drawn over blue
    for a, b, col, cold in cables:
        ax, ay, _ = ends[a]
        bx, by, _ = ends[b]
        body += f'<line x1="{ax:.1f}" y1="{ay:.1f}" x2="{bx:.1f}" y2="{by:.1f}" stroke="{INK}" stroke-width="{cable_w + 7}" stroke-linecap="round"/>\n'
        body += f'<line x1="{ax:.1f}" y1="{ay:.1f}" x2="{bx:.1f}" y2="{by:.1f}" stroke="{cold}" stroke-width="{cable_w}" stroke-linecap="round"/>\n'
        for e in (a, b):
            ex, ey, ang = ends[e]
            body += plug(ex, ey, ang, col, cold, sc, small)
    if small:   # bigger skull so it survives at 16-32 px
        body += f'<g transform="translate(128 116) scale(1.14) translate(-128 -116)">{skull(small)}</g>\n'
    else:
        body += skull(small)
    return doc(body, SKULL_CLIP)


# ---- Concept 2: Signal Flag — a jack plug flying a level-meter flag ------------
def signal_flag(small=False):
    body = tile()
    mx = 58                      # mast (plug sleeve) centre x
    n, bw, gap = (7, 16, 6) if not small else (5, 24, 7)
    x0 = mx + 14
    amp = 9
    sw = 3.2 if not small else 5
    # flag bars, waving
    bars = ""
    for i in range(n):
        t = i * (6.0 / n)
        top = 50 + amp * math.sin(t) + i * 1.2
        bot = 150 + amp * math.sin(t + 0.25) - i * 1.2
        x = x0 + i * (bw + gap)
        bars += f'<rect x="{x:.1f}" y="{top:.1f}" width="{bw}" height="{bot - top:.1f}" rx="{4 if not small else 5}" fill="url(#flagfill)" stroke="{INK}" stroke-width="{sw}"/>\n'
    x_end = x0 + n * bw + (n - 1) * gap
    defs = f'''<linearGradient id="flagfill" gradientUnits="userSpaceOnUse" x1="{x0}" y1="0" x2="{x_end}" y2="0">
    <stop offset="0" stop-color="{BLUE}"/>
    <stop offset="1" stop-color="{GREEN}"/>
  </linearGradient>'''
    body += bars
    # skull emblem on the flag
    fx, fy = (x0 + x_end) / 2, 98
    if small:
        body += f'<g fill="{INK}" stroke="{INK}" stroke-width="8"><circle cx="{fx}" cy="{fy - 4}" r="24"/><rect x="{fx - 13}" y="{fy + 6}" width="26" height="22" rx="6"/></g>\n'
        body += f'<g fill="{BONE}"><circle cx="{fx}" cy="{fy - 4}" r="24"/><rect x="{fx - 13}" y="{fy + 6}" width="26" height="22" rx="6"/></g>\n'
        body += f'<circle cx="{fx - 9}" cy="{fy - 2}" r="7" fill="{DARK}"/><circle cx="{fx + 9}" cy="{fy - 2}" r="7" fill="{DARK}"/>\n'
    else:
        body += f'<g fill="{INK}" stroke="{INK}" stroke-width="7"><circle cx="{fx}" cy="{fy - 5}" r="23"/><rect x="{fx - 13}" y="{fy + 4}" width="26" height="22" rx="6"/></g>\n'
        body += f'<g fill="{BONE}"><circle cx="{fx}" cy="{fy - 5}" r="23"/><rect x="{fx - 13}" y="{fy + 4}" width="26" height="22" rx="6"/></g>\n'
        body += f'<circle cx="{fx - 9}" cy="{fy - 3}" r="6.5" fill="{DARK}"/><circle cx="{fx + 9}" cy="{fy - 3}" r="6.5" fill="{DARK}"/>\n'
        body += f'<path d="M{fx} {fy + 4} l-3.5 6 h7 z" fill="{DARK}"/>\n'
        for tx in (-6, 0, 6):
            body += f'<line x1="{fx + tx}" y1="{fy + 16}" x2="{fx + tx}" y2="{fy + 23}" stroke="{DARK}" stroke-width="2.5" stroke-linecap="round"/>\n'
    # mast = plug standing upright, tip at the top
    body += f'<g stroke="{INK}" stroke-width="{sw}" stroke-linejoin="round">\n'
    body += f'  <rect x="{mx - 6}" y="56" width="12" height="118" fill="url(#metalH)"/>\n'
    if not small:
        body += f'  <rect x="{mx - 6}" y="50" width="12" height="6" fill="{DARK}"/>\n'
        body += f'  <path d="M{mx - 6} 50 V44 C{mx - 6} 38 {mx - 2.5} 33 {mx} 33 C{mx + 2.5} 33 {mx + 6} 38 {mx + 6} 44 V50 Z" fill="url(#metalH)"/>\n'
    else:
        body += f'  <path d="M{mx - 6} 56 V44 C{mx - 6} 38 {mx - 2.5} 33 {mx} 33 C{mx + 2.5} 33 {mx + 6} 38 {mx + 6} 44 V56 Z" fill="url(#metalH)"/>\n'
    body += f'  <rect x="{mx - 9}" y="172" width="18" height="7" rx="1.5" fill="{METAL_D}"/>\n'
    body += f'  <rect x="{mx - 14}" y="178" width="28" height="36" rx="6" fill="{BLUE}"/>\n'
    body += f'  <path d="M{mx - 8} 213 L{mx - 6} 226 H{mx + 6} L{mx + 8} 213 Z" fill="{BLUE_D}"/>\n'
    body += '</g>\n'
    if not small:
        body += f'<rect x="{mx - 11}" y="182" width="6" height="28" rx="3" fill="#ffffff" fill-opacity="0.3"/>\n'
    return doc(body, defs)


# ---- Concept 3: Hook Jack — a jack plug bent into a pirate's hook ---------------
def hook_jack(small=False):
    body = tile()
    sx = 154          # shaft x
    rot = 'rotate(14 128 140)'
    r = 38            # hook radius
    hx = sx - 2 * r   # descending (point) side x
    top = 104         # where the curve starts
    w = 20 if not small else 26
    defs = f'''<clipPath id="tileclip"><rect x="8" y="8" width="240" height="240" rx="54"/></clipPath>
  <linearGradient id="hookmetal" gradientUnits="userSpaceOnUse" x1="{hx - 20}" y1="0" x2="{sx + 20}" y2="0">
    <stop offset="0" stop-color="{METAL_M}"/>
    <stop offset="0.5" stop-color="{METAL_L}"/>
    <stop offset="1" stop-color="{METAL_D}"/>
  </linearGradient>'''
    # cable leaving the tile
    cw = 14 if not small else 20
    cable = f'M{sx} 214 C{sx} 240 {sx + 30} 244 {sx + 60} 290'
    body += f'<g clip-path="url(#tileclip)"><g transform="{rot}">\n'
    body += f'  <path d="{cable}" fill="none" stroke="{INK}" stroke-width="{cw + 8}" stroke-linecap="round"/>\n'
    body += f'  <path d="{cable}" fill="none" stroke="{BLUE_D}" stroke-width="{cw}" stroke-linecap="round"/>\n'
    body += '</g></g>\n'
    body += f'<g transform="{rot}">\n'
    # hook shaft + curve (metal sleeve)
    hook = f'M{sx} 168 V{top} A{r} {r} 0 0 0 {hx} {top} V{top + 16}'
    body += f'<path d="{hook}" fill="none" stroke="{INK}" stroke-width="{w + 8}" stroke-linejoin="round"/>\n'
    body += f'<path d="{hook}" fill="none" stroke="url(#hookmetal)" stroke-width="{w}"/>\n'
    if not small:
        body += f'<path d="M{sx - 5} 160 V{top} A{r - 5} {r - 5} 0 0 0 {hx + 5 + 0} {top - 0}" fill="none" stroke="#ffffff" stroke-opacity="0.45" stroke-width="3" stroke-linecap="round"/>\n'
    # TRS bands + tip on the hook's point
    hw = w / 2
    y = top + 16
    sw = 3.2 if not small else 5
    body += f'<g stroke="{INK}" stroke-width="{sw}" stroke-linejoin="round">\n'
    if small:
        body += f'  <rect x="{hx - hw}" y="{y}" width="{w}" height="7" fill="{DARK}"/>\n'
        body += f'  <path d="M{hx - hw} {y + 7} H{hx + hw} V{y + 12} L{hx + 3} {y + 34} Q{hx} {y + 38} {hx - 3} {y + 34} L{hx - hw} {y + 12} Z" fill="url(#hookmetal)"/>\n'
    else:
        body += f'  <rect x="{hx - hw}" y="{y}" width="{w}" height="5" fill="{DARK}"/>\n'
        body += f'  <rect x="{hx - hw}" y="{y + 5}" width="{w}" height="11" fill="url(#hookmetal)"/>\n'
        body += f'  <rect x="{hx - hw}" y="{y + 16}" width="{w}" height="5" fill="{DARK}"/>\n'
        body += f'  <path d="M{hx - hw} {y + 21} H{hx + hw} V{y + 25} L{hx + 2.5} {y + 45} Q{hx} {y + 49} {hx - 2.5} {y + 45} L{hx - hw} {y + 25} Z" fill="url(#hookmetal)"/>\n'
    # collar + barrel (the cuff)
    body += f'  <rect x="{sx - 16}" y="164" width="32" height="10" rx="2" fill="{METAL_D}"/>\n'
    body += f'  <path d="M{sx - 22} 174 H{sx + 22} L{sx + 25} 214 H{sx - 25} Z" fill="{BLUE}"/>\n'
    body += '</g>\n'
    if not small:
        for gy in (184, 194, 204):
            body += f'<line x1="{sx - 15}" y1="{gy}" x2="{sx + 15}" y2="{gy}" stroke="{BLUE_D}" stroke-width="3" stroke-linecap="round"/>\n'
        body += f'<path d="M{sx - 17} 178 L{sx - 19} 210" stroke="#ffffff" stroke-opacity="0.35" stroke-width="4" stroke-linecap="round"/>\n'
    body += '</g>\n'
    return doc(body, defs)


CONCEPTS = {
    "jolly-patch": jolly_patch,
    "signal-flag": signal_flag,
    "hook-jack": hook_jack,
}

"""Compose docs/hero.svg: an architecture plate above a recorded flame graph."""
import re, sys

flame = open(sys.argv[1]).read()
box = re.search(r'viewBox="0 0 (\d+) (\d+)"', flame)
fw, fh = int(box[1]), int(box[2])
inner = flame[flame.index("\n") + 1 : flame.rindex("</svg>")]
inner = re.sub(r"<rect width=.*?</text>\n", "", inner, count=1)
INK, SOFT, PAPER = "#26323a", "#6b7780", "#fbf7f0"
W, FLAME_Y, scale = 1240, 560, 1160 / fw
H = int(FLAME_Y + fh * scale + 20)
o = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" font-family="Georgia, serif">',
     '<defs><marker id="a" viewBox="0 0 10 10" refX="9" refY="5" markerWidth="7" markerHeight="7" orient="auto"><path d="M0 0L10 5L0 10z" fill="#26323a"/></marker></defs>',
     f'<rect width="{W}" height="{H}" fill="{PAPER}"/>',
     f'<text x="40" y="58" font-size="34" fill="{INK}">Quillwort</text>',
     f'<text x="206" y="58" font-size="17" fill="{SOFT}">from source text to native code, and back when a guess fails</text>']

def block(x, y, w, h, title, lines, fill):
    o.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="5" fill="{fill}" stroke="{INK}" stroke-width="1.3"/>')
    o.append(f'<text x="{x + 14}" y="{y + 25}" font-size="17" fill="{INK}">{title}</text>')
    for i, l in enumerate(lines):
        o.append(f'<text x="{x + 14}" y="{y + 47 + 17 * i}" font-size="12.5" fill="{INK}" font-family="ui-monospace, Menlo, monospace">{l}</text>')

def arrow(d, label=None, lx=0, ly=0):
    o.append(f'<path d="{d}" fill="none" stroke="{INK}" stroke-width="1.5" marker-end="url(#a)"/>')
    if label: o.append(f'<text x="{lx}" y="{ly}" font-size="12.5" font-style="italic" fill="{SOFT}" text-anchor="middle">{label}</text>')

G, B, R, Y, V = "#dfeadb", "#dbe7ee", "#f3ddd5", "#f4ead0", "#e7e0ee"
block(40, 90, 200, 118, "Reader", ["UTF-8, datum labels", "numbers read exactly", "line and column", "on every pair"], G)
block(300, 90, 250, 118, "Expander", ["sets of scopes", "syntax-rules", "libraries", "letrec* to fix groups"], G)
block(610, 90, 270, 118, "Core optimiser", ["inlining, propagation", "loops by contification", "lambda lifting", "flat and shared closures"], G)
block(940, 90, 260, 118, "Register bytecode", ["frame slots = registers", "8 bytes an instruction", "liveness = stack maps", "type feedback bytes"], Y)
arrow("M240 149H296"); arrow("M550 149H606"); arrow("M880 149H936")
block(40, 290, 330, 118, "Native tier (x86-64)", ["type inference from feedback", "unboxed flonum webs", "linear scan, own encoder", "W^X pages, OSR at loop headers"], R)
block(455, 290, 330, 118, "Interpreter", ["every platform, every construct", "records operand types", "all returns and errors", "land here"], Y)
block(870, 290, 330, 118, "Numeric tower", ["fixnum, bignum, ratio, flonum, complex", "Karatsuba, Toom-3, NTT", "Burnikel-Ziegler division", "shortest printing (Schubfach)"], V)
arrow("M1070 208V248H620V286", "compile", 850, 241)
arrow("M455 325H374", "hot", 412, 317)
arrow("M370 375H451", "deopt", 412, 393)
arrow("M785 349H866")
block(40, 440, 560, 84, "Segmented stack", ["capture: hand the segment over, copy nothing", "return: copy one frame back; one-shot: switch segments"], B)
block(640, 440, 560, 84, "Generational heap", ["bump nursery, copied into a mark-region old space", "write barrier, sparse-block evacuation, ephemerons, finalisers"], B)
o.append(f'<text x="40" y="{FLAME_Y}" font-size="15" fill="{SOFT}">Flame graph recorded by --profile while the Earley parser in programs/ counts parse trees</text>')
o.append(f'<g transform="translate(34 {FLAME_Y}) scale({scale:.4f})" font-family="ui-monospace, Menlo, monospace" font-size="11">{inner}</g></svg>')
open(sys.argv[2], "w").write("\n".join(o) + "\n")

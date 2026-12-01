"""Record a real REPL session as docs/repl.svg. Usage: repl_svg.py QUILLWORT OUT"""
import sys, html
from term import Terminal

FILL = {"": "#e8e6df", "num": "#d7a6f2", "lit": "#7fd1c8", "key": "#8ab4f8", "str": "#a8d08d",
        "dim": "#8b8f98", "match": "#ffd479"}
t = Terminal([sys.argv[1]])
for keys in ["(define (fact n)\r", "  (if (= n 0) 1 (* n (fact (- n 1)))))\r", "(fact 40)\r",
             "(exact->in\t 1/3)\r", "(call-with-values (lambda () (exact-integer-sqrt 1000000)) list)\r",
             "(map (lambda (x) (/ x 6)) '(1 2 3))\r", "(car (cdr '(1)))\r",
             "(string-upcase \"straße\")\r", "\x1b[A\x1b[A\x1b[A\x1b[A\r"]:
    t.send(keys)
t.close()
rows = [r for r in t.rows if r]
W, LH = 860, 19
H = len(rows) * LH + 44
out = [f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {W} {H}" font-family="ui-monospace, Menlo, Consolas, monospace" font-size="14">',
       f'<rect width="{W}" height="{H}" rx="10" fill="#1d2026"/>']
for k, c in enumerate(("#e06c60", "#e3b341", "#6fbf73")):
    out.append(f'<circle cx="{20 + 18 * k}" cy="17" r="5.5" fill="{c}"/>')
for n, row in enumerate(rows):
    spans, i = [], 0
    while i < len(row):
        j = i
        while j < len(row) and row[j][1] == row[i][1]: j += 1
        s = html.escape("".join(c for c, _ in row[i:j])).replace(" ", " ")
        spans.append(f'<tspan fill="{FILL[row[i][1]]}">{s}</tspan>')
        i = j
    out.append(f'<text x="18" y="{50 + n * LH}">{"".join(spans)}</text>')
out.append("</svg>")
open(sys.argv[2], "w", encoding="utf-8").write("\n".join(out) + "\n")
print(t.text())

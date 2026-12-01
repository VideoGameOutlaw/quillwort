"""Numeric tower checked against Python integers, fractions and floats."""
import math, random, struct, subprocess, sys
from fractions import Fraction

if hasattr(sys, "set_int_max_str_digits"): sys.set_int_max_str_digits(0)

def batch(qw, prog, lines):
    p = subprocess.run([qw, "-e", prog], input="\n".join(lines) + "\n", capture_output=True, text=True, timeout=300)
    out = p.stdout.split("\n")
    if out and out[-1] == "": out.pop()
    if len(out) != len(lines): return None, p.stderr[-300:] + f" ({len(out)} of {len(lines)} lines)"
    return out, ""

LOOP = """(let loop () (let ((l (read))) (if (not (eof-object? l)) (begin (write (guard (e (#t 'err)) %s)) (newline) (loop)))))"""

def fmt(f):
    f = Fraction(f)
    return str(f.numerator) if f.denominator == 1 else f"{f.numerator}/{f.denominator}"

def rint(rng, big):
    bits = rng.choice([4, 30, 61, 62, 63, 64, 65, 128, 300] + ([1500, 5000, 20000] if big else []))
    v = rng.getrandbits(bits)
    if rng.random() < .15: v = (1 << bits) - rng.randrange(3)
    if rng.random() < .1: v = (1 << bits) + rng.randrange(3)
    return -v if rng.random() < .4 else v

def check(name, qw, prog, cases):
    lines = [c[0] for c in cases]
    out, err = batch(qw, LOOP % prog, lines)
    if out is None: return name, [err], len(cases)
    bad = [(l[:80], g[:80], w[:80]) for (l, w), g in zip(cases, out) if g != w]
    return name, bad, len(cases)

def tdiv(a, b):
    q = abs(a) // abs(b)
    return -q if (a < 0) != (b < 0) else q

def run_all(qw, n):
    rng = random.Random(7)
    ints, rats, sq, sh, cmps, txt = [], [], [], [], [], []
    for i in range(n):
        a, b = rint(rng, i % 400 == 0), rint(rng, i % 400 == 0)
        ops = [("+", a + b), ("-", a - b), ("*", a * b), ("gcd", math.gcd(a, b)),
               ("bitwise-and", a & b), ("bitwise-ior", a | b), ("bitwise-xor", a ^ b)]
        if b: ops += [("quotient", tdiv(a, b)), ("remainder", a - b * tdiv(a, b)), ("modulo", a % b), ("floor-quotient", a // b)]
        op, r = rng.choice(ops)
        ints.append((f"({op} {a} {b})", str(r)))
        fa, fb = Fraction(a, abs(rint(rng, False)) + 1), Fraction(b, abs(rint(rng, False)) + 1)
        ops = [("+", fa + fb), ("-", fa - fb), ("*", fa * fb)] + ([("/", fa / fb)] if fb else [])
        op, r = rng.choice(ops)
        rats.append((f"({op} {fmt(fa)} {fmt(fb)})", fmt(r)))
        s = math.isqrt(abs(a))
        sq.append((f"(call-with-values (lambda () (exact-integer-sqrt {abs(a)})) list)", f"({s} {abs(a) - s * s})"))
        k = rng.randrange(-300, 300)
        sh.append((f"(arithmetic-shift {a} {k})", str(a << k if k >= 0 else a >> -k)))
        x = random_double(rng)
        if math.isfinite(x) and abs(x) < 1e300:
            c = (Fraction(x) > fa) - (Fraction(x) < fa)
            cmps.append((f"(list (< {lit(x)} {fmt(fa)}) (= {lit(x)} {fmt(fa)}) (> {lit(x)} {fmt(fa)}))",
                         "(%s %s %s)" % tuple("#t" if c == v else "#f" for v in (-1, 0, 1))))
        r = rng.choice([2, 8, 10, 16])
        digits = {2: "b", 8: "o", 10: "d", 16: "x"}[r]
        txt.append((f'(list (string->number (number->string {a} {r}) {r}) (number->string {a} {r}))',
                    f'({a} "{format(a, digits)}")'))
    yield check("integers", qw, "(eval l)", ints)
    yield check("rationals", qw, "(eval l)", rats)
    yield check("exact-integer-sqrt", qw, "(eval l)", sq)
    yield check("shifts", qw, "(eval l)", sh)
    yield check("mixed comparison", qw, "(eval l)", cmps)
    yield check("radix text", qw, "(eval l)", txt)
    cases = []
    for bits in (20000, 60000, 150000, 300000):
        for _ in range(3):
            a, b = rng.getrandbits(bits) | 1, rng.getrandbits(bits // rng.choice([1, 2, 3])) | 1
            c = rng.getrandbits(bits // 2)
            p = a * b + min(c, b - 1)
            h = lambda v: "#x%x" % v
            cases.append((f"(let ((p {h(p)}) (b {h(b)})) (list (= (quotient p b) {h(p // b)}) (= (remainder p b) {h(p % b)}) (= (+ (* {h(a)} b) {h(min(c, b - 1))}) p)))",
                          "(#t #t #t)"))
    yield check("huge multiply and divide", qw, "(eval l)", cases)
    dec = [(f"(string=? (number->string #x{v:x}) (car (list \"{v}\")))", "#t") for v in (rng.getrandbits(b) for b in (3000, 9000, 14000))]
    yield check("huge decimal", qw, "(eval l)", dec)
    yield floats_print(qw, rng, n)
    yield floats_read(qw, rng, n)
    yield check("rational to double", qw, "(inexact l)",
                [(fmt(f), py_float(float(f))) for f in (Fraction(rng.getrandbits(rng.choice([60, 200, 1000])) + 1, rng.getrandbits(rng.choice([60, 200, 1100])) + 1) for _ in range(n)) if 0 < float_ok(f) ])

def float_ok(f):
    try: return 1 if float(f) < 1e308 else 0
    except OverflowError: return 0

def random_double(rng):
    k = rng.random()
    if k < .5:
        while True:
            d = struct.unpack("<d", struct.pack("<Q", rng.getrandbits(64)))[0]
            if math.isfinite(d): return d
    if k < .7: return rng.uniform(-1000, 1000)
    if k < .8: return float(rng.getrandbits(60))
    if k < .9: return math.ldexp(1.0, rng.randrange(-1074, 1023))
    return round(rng.uniform(-100, 100), rng.randrange(5))

def lit(d):
    return repr(d)

def py_float(d):
    """Quillwort's layout of Python's shortest digits."""
    if d == 0: return "-0.0" if math.copysign(1, d) < 0 else "0.0"
    s = repr(abs(d))
    if "e" in s: mant, e = s.split("e"); e = int(e)
    else: mant, e = s, 0
    ip, _, fp = mant.partition(".")
    digits = (ip + fp).lstrip("0")
    point = len(ip) + e - (len(ip + fp) - len((ip + fp).lstrip("0")))
    digits = digits.rstrip("0")
    n = len(digits)
    if point > 21 or point < -6: t = digits[0] + ("." + digits[1:] if n > 1 else "") + "e%d" % (point - 1)
    elif point <= 0: t = "0." + "0" * -point + digits
    elif point >= n: t = digits + "0" * (point - n) + ".0"
    else: t = digits[:point] + "." + digits[point:]
    return ("-" if d < 0 else "") + t

def floats_print(qw, rng, n):
    ds = [random_double(rng) for _ in range(n)] + [5e-324, 2.2250738585072014e-308, 1.7976931348623157e308, 0.0, -0.0, 1e23, 9007199254740993.0]
    return check("float printing", qw, "l", [(lit(d), py_float(d)) for d in ds])

def floats_read(qw, rng, n):
    cases = []
    for _ in range(n):
        digits = "".join(rng.choice("0123456789") for _ in range(rng.choice([3, 15, 17, 19, 25, 60, 400])))
        s = digits[0] + "." + digits[1:] + "e%d" % rng.randrange(-330, 309)
        if rng.random() < .1: # halfway cases
            d = abs(random_double(rng)) or 1.0
            if d < 1e300 and d > 1e-280:
                f = (Fraction(d) + Fraction(math.nextafter(d, math.inf))) / 2
                k = 0
                while f.denominator != 1 and k < 800: f *= 10; k += 1
                s = "%de-%d" % (f.numerator, k) if f.denominator == 1 else s
        v = float(s)
        if math.isfinite(v): cases.append((s, py_float(v)))
    return check("float reading", qw, "l", cases)

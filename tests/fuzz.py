"""Random programs run in every execution mode, and random reader input."""
import random, subprocess, os

class Gen:
    """Closed, terminating programs: procedures f0..fn, each calling only
    earlier ones or itself with a decreasing counter."""
    def __init__(self, seed):
        self.r = random.Random(seed)
    def const(self):
        r = self.r
        return r.choice([str(r.randrange(-5, 100)), str(r.randrange(-5, 10)), "1.5", "0.25", "-2.0", "+nan.0", "-0.0", "1e300", "-inf.0", "1/3", "#t", "#f", "'()",
                         "'(1 2 3)", "\"ab\"", "#\\a", "4611686018427387903", "-4611686018427387904", "100000000000000000000", "'#(1 2.5 x)"])
    def expr(self, vs, d, funs):
        r = self.r
        if d <= 0: return r.choice(vs) if vs and r.random() < .7 else self.const()
        k = r.randrange(27)
        e = lambda: self.expr(vs, d - 1, funs)
        if k < 5: return f"({r.choice(['+', '-', '*', '+', '-'])} {e()} {e()})"
        if k == 5: return f"({r.choice(['quotient', 'modulo', '/', 'max', 'remainder', 'expt'])} {e()} {r.choice(['2', '3', '0', '7', '2.0'])})"
        if k == 6: return f"(if ({r.choice(['<', '=', '>', '<=', 'eqv?', 'equal?'])} {e()} {e()}) {e()} {e()})"
        if k == 7: v = f"v{r.randrange(50)}"; return f"(let (({v} {e()})) {self.expr(vs + [v], d - 1, funs)})"
        if k == 8: return f"(cons {e()} {e()})"
        if k == 9: return f"({r.choice(['car', 'cdr', 'null?', 'pair?', 'not', 'abs', 'sqrt', 'list', 'vector', 'exact', 'inexact'])} {e()})"
        if k == 10 and funs: f = r.choice(funs); return f"({f} {r.randrange(6)} {e()})"
        if k == 11: v = f"v{r.randrange(50)}"; return f"(map (lambda ({v}) {self.expr(vs + [v], d - 2, funs)}) (list {e()} {e()}))"
        if k == 12:
            i, a = f"i{r.randrange(50)}", f"a{r.randrange(50)}"
            body = self.expr(vs + [i, a], d - 1, funs)
            return f"(let loop (({i} 0) ({a} {e()})) (if (< {i} {r.randrange(1, 40)}) (loop (+ {i} 1) {body}) {a}))"
        if k == 13: return f"(guard (c (#t (list 'caught (if (error-object? c) 'err c)))) {e()})"
        if k == 14: return f"(call/cc (lambda (k) (+ 1 (k {e()}))))"
        if k == 15 and vs: v = r.choice(vs); return f"(begin (set! {v} {e()}) {v})"
        if k == 16: v = f"v{r.randrange(50)}"; return f"(let (({v} (vector {e()} {e()} {e()}))) (vector-set! {v} 1 {e()}) (vector-ref {v} {r.choice(['0', '1', '2', '3'])}))"
        if k == 17: return f"(call-with-values (lambda () (values {e()} {e()})) (lambda (p q) {self.expr(vs + ['p', 'q'], d - 1, funs)}))"
        if k == 18: return f"((lambda (x . r) (cons x r)) {e()} {e()})"
        if k == 19: return f"(and {e()} (or {e()} {e()}))"
        if k == 20: # mutually recursive closures over shared variables
            w = self.r.sample(range(100, 150), 3); a, b, c = (f"v{x}" for x in w)
            body = lambda: self.expr(vs + [a, b, c, "m"], d - 2, [])
            return (f"(let (({a} {e()}) ({b} {e()}) ({c} {e()})) (letrec ((even (lambda (m) (if (<= m 0) (list {a} {b} {c} {body()}) (odd (- m 1)))))"
                    f" (odd (lambda (m) (if (<= m 0) (vector {c} {a} {b}) (even (- m {r.randrange(1, 3)})))))) (list even odd) (even {r.randrange(9)})))")
        if k == 21: # a continuation entered more than once
            return f"(let ((kk #f) (n 0) (acc '())) (let ((got (call/cc (lambda (c) (set! kk c) {e()})))) (set! acc (cons got acc)) (set! n (+ n 1)) (if (< n 3) (kk (list n {e()})) acc)))"
        if k == 22:
            return f"(let ((trace '())) (let ((got (call/cc (lambda (esc) (dynamic-wind (lambda () (set! trace (cons 'in trace))) (lambda () (if {e()} (esc {e()}) {e()})) (lambda () (set! trace (cons 'out trace)))))))) (cons got trace)))"
        if k == 23: return f"(let-values (((a . b) (apply values (list {e()} {e()} {e()})))) (cons b a))"
        if k >= 25: # flonum loop with comparisons, the unboxed path
            x, y, i = "wx", "wy", "wi"
            op = lambda: r.choice(["+", "-", "*", "/"])
            fe = lambda: r.choice([x, y, "0.5", "1.25", "2", "-3.0"])
            cmp = r.choice(["<", ">", "<=", ">=", "="])
            return (f"(let loop (({i} 0) ({x} {r.choice(['0.0', '1.5', '-1e308', '3'])}) ({y} 0.75)) (if (= {i} {r.randrange(30, 90)}) (list {x} {y}) "
                    f"(if ({cmp} {fe()} {fe()}) (loop (+ {i} 1) ({op()} {fe()} {fe()}) ({op()} {fe()} ({op()} {fe()} {fe()}))) "
                    f"(loop (+ {i} 1) ({op()} {fe()} {y}) {r.choice([x, '(sqrt (* ' + y + ' ' + y + '))', '(+ ' + x + ' ' + i + ')'])}))))")
        v = f"v{r.randrange(50)}"
        return f"(let (({v} (cons {e()} '()))) (set-cdr! {v} {e()}) (string-append (if (string? (cdr {v})) (cdr {v}) \"none\") (number->string (if (number? (car {v})) (car {v}) 7))))"
    def program(self):
        r, out, funs = self.r, [], []
        out.append("(define (show x) (write x) (newline))")
        for i in range(r.randrange(1, 4)):
            f = f"f{i}"
            out.append(f"(define ({f} n x) (if (<= n 0) x (let ((y ({f} (- n 1) {self.expr(['x'], 2, funs)}))) {self.expr(['n', 'x', 'y'], 3, funs)})))")
            funs.append(f)
        for _ in range(4):
            body = self.expr(["n"], 4, funs)
            out.append(f"(define (t n) (guard (c (#t (if (error-object? c) (condition-kind c) c))) (let ((s {body})) s)))")
            out.append("(do ((i 0 (+ i 1))) ((= i 30)) (let ((v (t i))) (if (< i 3) (show v) (if (= i 29) (show (equal-hash v))))))")
        return "\n".join(out)

def run(qw, flags, path):
    try:
        p = subprocess.run([qw] + flags + [path], capture_output=True, text=True, errors="replace", timeout=20)
        return p.returncode, p.stdout[:200000]
    except subprocess.TimeoutExpired:
        return "timeout", ""

def differential(qw, modes, n, seed):
    bad, tmp, done = [], "/tmp/quillwort-fuzz-%d.scm" % os.getpid(), 0
    for i in range(n):
        src = Gen(seed * 1000003 + i).program()
        open(tmp, "w").write("(import (quillwort base))\n" + src + "\n")
        ref = run(qw, ["--interp"], tmp)
        if ref[0] == "timeout" or len(ref[1]) > 150000: continue
        done += 1
        for name, flags in list(modes.items()) + [("stress", ["--nursery", "64", "--gc-stress", "--jit-threshold", "5"])]:
            got = run(qw, flags, tmp)
            if got[0] == "timeout" and name == "stress": continue
            if got != ref:
                bad.append((i, name, ref[0], got[0]))
                open("/tmp/quillwort-fuzz-fail-%d-%s.scm" % (i, name), "w").write(open(tmp).read())
    os.unlink(tmp)
    return done, bad

def reader(qw, n, seed):
    r = random.Random(seed)
    alphabet = list("()()()'`,@#|\\\";. \n01ae+-/iu8xtf") + ["#(", "#u8(", "#\\", "#;", "#|", "|#", "#0=", "#0#", "λ", "\\x3bb;", "1/2", "+inf.0", "#!fold-case"]
    bad, texts = [], []
    for _ in range(n): texts.append("".join(r.choice(alphabet) for _ in range(r.randrange(1, 60))))
    prog = ("(let loop () (let ((s (guard (e (#t 'bad)) (read)))) (if (string? s) (begin "
            "(write (guard (e ((read-error? e) 'read-error) (#t 'other)) (let ((p (open-input-string s))) (let l ((n 0)) "
            "(let ((d (read p))) (if (eof-object? d) n (let* ((o (open-output-string)) (x (begin (write d o) (get-output-string o))) "
            "(d2 (read (open-input-string x))) (o2 (open-output-string))) (write d2 o2) (if (string=? x (get-output-string o2)) (l (+ n 1)) (list 'roundtrip x))))))))) (newline) (loop)))))")
    quote = lambda t: '"' + t.replace("\\", "\\\\").replace('"', '\\"') + '"'
    p = subprocess.run([qw, "-e", prog], input="\n".join(map(quote, texts)), capture_output=True, text=True, errors="replace", timeout=120)
    lines = p.stdout.strip().split("\n")
    if p.returncode not in (0,): bad.append(("exit", p.returncode, p.stderr[-200:]))
    for t, l in zip(texts, lines):
        if l.startswith("(roundtrip") or l == "other": bad.append((t, l))
    if len(lines) < n: bad.append(("lines", len(lines), n))
    return n, bad

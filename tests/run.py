"""Run every suite. Usage: run.py --qw PATH [--quick] [suite ...]"""
import argparse, os, subprocess, sys, tempfile, time
import arith, fuzz

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MODES = {
    "interp": ["--interp"],
    "jit": ["--jit-threshold", "20"],
    "deopt": ["--jit-threshold", "5", "--deopt-period", "13"],
    "verify": ["--jit-threshold", "20", "--nursery", "256", "--gc-verify"],
    "O0": ["-O0", "--interp"],
}

def run(qw, args, timeout=400, text=None):
    p = subprocess.run([qw] + args, cwd=ROOT, input=text, capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=timeout)
    return p.returncode, p.stdout, p.stderr

def tools(qw, report):
    tmp = tempfile.mkdtemp()
    lib = os.path.join(os.path.dirname(qw), "libquillwort.a")
    cc = os.environ.get("CC", "cc")
    if os.path.exists(lib):
        for f in sorted(os.listdir(os.path.join(ROOT, "programs"))):
            c, exe = os.path.join(tmp, "o.c"), os.path.join(tmp, "o")
            code = run(qw, ["--emit-c", c, "programs/" + f])[0]
            link = subprocess.run([cc, "-O1", "-I" + os.path.join(ROOT, "src"), c, lib, "-lm", "-o", exe]).returncode
            got = run(exe, [])[1] if not code and not link else None
            expected = open(os.path.join(ROOT, "tests/expected", f[:-4] + ".txt"), encoding="utf-8").read()
            report("emit-c " + f, got == expected)
    svg = os.path.join(tmp, "p.svg")
    src = os.path.join(tmp, "p.scm")
    open(src, "w").write("(define (spin n) (if (= n 0) 0 (+ 1 (spin (- n 1)))))\n(do ((i 0 (+ i 1))) ((= i 100000)) (spin 1000))\n")
    run(qw, ["--profile", svg, src])
    text = open(svg).read()
    report("profiler", text.startswith("<svg") and text.rstrip().endswith("</svg>") and ">spin</text>" in text)
    open(src, "w").write("(define (double x) (let ((y (* 2 x))) (list x y) y))\n(display\n  (double (car (list 21))))\n")
    code, out, err = run(qw, ["--debug", src], text="b 1\nc\nc\nl\nbt\n" + "c\n" * 9)
    report("debugger", code == 0 and out == "42" and "x = 21" in err and "y = 42" in err and ":3:" in err, err[-200:].replace("\n", "|"))
    out = run(qw, ["-e", "(define (f x) (+ x 1)) (disassemble f)"])[1]
    report("disassembler", "ADDI" in out and "RET" in out)
    open(os.path.join(tmp, "inc.scm"), "w").write("(DEFINE FromInclude 7)\n")
    open(src, "w").write('(include-ci "%s")(write frominclude)' % os.path.join(tmp, "inc.scm"))
    report("include-ci", run(qw, [src])[1] == "7")
    code, out, err = run(qw, [], text="(+ 1\n2)\n(car 5)\n\"ok\"\n")
    report("repl on a pipe", out == '3\n"ok"\n' and "car: expected pair" in err)
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    from term import Terminal
    t = Terminal([qw])
    for keys in ["(define long-name 41)\r", "(+ long-n\t 1)\r", "(list 1\r2)\r", "\x1b[A\x1b[A\x1b[A\x1b[D\x7f2\r", "(+ 9 9\x01\x05)\r"]: t.send(keys)
    t.send("(let loop () (loop))\r", 0.4)
    os.kill(t.pid, 2)
    t.read(1.0)
    report("interrupt", "Error: interrupted" in t.text())
    status, screen = t.close(), t.text()
    report("repl on a terminal", status == 0 and "\n42\n" in screen and "(1 2)" in screen and "\n43\n" in screen and "\n18\n" in screen, "" if "\n43\n" in screen else repr(screen))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--qw", required=True)
    ap.add_argument("--quick", action="store_true")
    ap.add_argument("suites", nargs="*")
    a = ap.parse_args()
    qw = os.path.abspath(a.qw)
    failures = []
    def want(s): return not a.suites or s in a.suites
    def report(name, ok, detail=""):
        print(("ok   " if ok else "FAIL ") + name + (" " + detail if detail else ""), flush=True)
        if not ok: failures.append(name)

    if want("conformance"):
        files = ["tests/r7rs/" + f for f in sorted(os.listdir(os.path.join(ROOT, "tests/r7rs")))]
        files += ["tests/hygiene.scm", "tests/control.scm", "tests/gc.scm", "tests/srfi.scm"]
        for mode, flags in MODES.items():
            for f in files:
                code, out, err = run(qw, flags + [f])
                report(f"{f} [{mode}]", code == 0, (out + err).strip().splitlines()[-1] if out + err else "")
    if want("programs"):
        for f in sorted(os.listdir(os.path.join(ROOT, "programs"))):
            expected = open(os.path.join(ROOT, "tests/expected", f[:-4] + ".txt"), encoding="utf-8").read()
            for mode, flags in MODES.items():
                code, out, err = run(qw, flags + ["programs/" + f])
                report(f"programs/{f} [{mode}]", code == 0 and out == expected, err.strip()[-200:])
    if want("stress"):
        for f in ["programs/regex.scm", "programs/infer.scm", "tests/r7rs/s5-programs.scm"]:
            for extra in (["--interp"], ["--jit-threshold", "5"]):
                base = run(qw, [f])[1]
                code, out, err = run(qw, ["--gc-stress"] + extra + [f], 300)
                report(f"gc-stress {f} {extra[0]}", code == 0 and out == base, err.strip()[-200:])
    if want("tools"): tools(qw, report)
    if want("arith"):
        for name, bad, total in arith.run_all(qw, 4000 if a.quick else 40000):
            report(f"arith {name}", not bad, f"{total} cases" + (f", first: {bad[0]}" if bad else ""))
    if want("fuzz"):
        n, bad = fuzz.differential(qw, MODES, 40 if a.quick else 200, seed=1)
        report("differential fuzz", not bad, f"{n} programs x {len(MODES) + 1} modes {bad[:1]}")
        n, bad = fuzz.reader(qw, 300 if a.quick else 1500, seed=2)
        report("reader fuzz", not bad, f"{n} inputs {bad[:1]}")
    print(f"{len(failures)} failures")
    return 1 if failures else 0

if __name__ == "__main__":
    sys.exit(main())

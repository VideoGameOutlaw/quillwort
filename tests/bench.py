"""Best-of-three wall time: JIT, interpreter and python3, startup included."""
import argparse, os, subprocess, sys, time
ap = argparse.ArgumentParser(); ap.add_argument("--qw", required=True); a = ap.parse_args()
here = os.path.join(os.path.dirname(os.path.abspath(__file__)), "bench")
def best(cmd):
    times, out = [], None
    for _ in range(3):
        t = time.perf_counter()
        out = subprocess.run(cmd, capture_output=True, text=True).stdout
        times.append(time.perf_counter() - t)
    return min(times), out
print("| program | JIT | interpreter | python3 |\n| --- | ---: | ---: | ---: |")
for f in sorted(os.listdir(here)):
    if not f.endswith(".scm"): continue
    name = f[:-4]
    j, oj = best([a.qw, os.path.join(here, f)])
    i, oi = best([a.qw, "--interp", os.path.join(here, f)])
    p, op = best([sys.executable, os.path.join(here, name + ".py")])
    note = "" if oj == oi == op else f" outputs differ: {oj!r} {oi!r} {op!r}"
    print(f"| {name} | {j:.2f} s | {i:.2f} s | {p:.2f} s |{note}", flush=True)

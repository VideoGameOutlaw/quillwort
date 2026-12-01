# Quillwort

Quillwort is an R7RS-small Scheme in plain C11 with a generational garbage collector and its own x86-64 compiler, and no dependencies beyond libc.

![Architecture of Quillwort above a flame graph recorded with its own profiler](docs/hero.svg)

> Built by Claude Opus 5.5, published as an experiment.

![A recorded REPL session](docs/repl.svg)

## Features

- The whole of R7RS-small: hygienic `syntax-rules`, libraries, `dynamic-wind`, multi-shot continuations, exceptions, promises, parameters, ports, `eval` and environments. SRFI 1, 13 (the common part), 41, 69, 133 and 158.
- Fixnums, bignums, exact rationals, flonums and rectangular complex numbers. Flonums print with the fewest digits that read back unchanged, and read correctly rounded.
- An interpreter that runs everywhere, and on x86-64 a speculative compiler that takes over hot code and hands it back when a guess fails.
- A copying nursery over a mark-region old generation, weak pairs, ephemerons, finalisers, a heap verifier and a stress mode that collects at every safepoint.
- A REPL with its own line editor, a sampling profiler that draws flame graphs, a source-level debugger, a disassembler, and a translator to C.

## Run

```
make -j4                          # or: cmake -B build && cmake --build build
build/quillwort                   # REPL
build/quillwort program.scm       # run a file
build/quillwort -e '(expt 2 100)' # evaluate
build/quillwort --profile out.svg program.scm
build/quillwort --debug program.scm
build/quillwort --emit-c out.c program.scm && cc -Isrc out.c build/libquillwort.a -lm
```

`quillwort --help` lists the other options. A C compiler with GNU extensions (gcc or clang) is enough to build; Python 3 is only needed for the tests.

## How it works

**Expander.** An identifier is a symbol plus a set of scopes. Every binding form adds a fresh scope to its body, and every macro expansion adds one to whatever the macro's template introduced. A reference means the binding with the largest scope set that is a subset of its own; two incomparable candidates are an error. Internal definition contexts get a scope of their own, with use-site scopes for macros defined in the same body. The result is a small tree language in which every variable is already resolved.

**Optimiser.** The tree is rewritten in direct style: constants and copies propagate, procedures used once or small enough are inlined, and calls to unmodified library primitives become primitive nodes. A procedure that is only tail called, with one common continuation, becomes a loop in its parent's frame. The remaining known procedures get their free variables as extra parameters when that makes them closed; otherwise closures are flat, and variables common to every member of a recursive group move to one shared record. Procedures without free variables are allocated once at compile time.

**Bytecode.** Registers are stack frame slots. The interpreter notes for each arithmetic instruction which kinds of operands it saw. A backward liveness pass over the bytecode, run the first time a frame is scanned, says which slots hold live values at each instruction. These bitmaps are the stack maps, so the collector never guesses.

**Native tier.** When a counter trips, the procedure is compiled again. Type inference runs forward over the bytecode, seeded by the recorded operand kinds; code that never ran becomes an exit. Live ranges that meet through control flow are joined into webs. A web that is always a flonum and crosses no call lives unboxed in an xmm register, and linear scan assigns the rest to general registers. Values that live across a Scheme call stay in their frame slot, so native and interpreted frames look the same. A failed guard stores the live registers into the frame and continues in the interpreter at that instruction; repeated failures discard the code so that it is rebuilt with wider types. Loops are entered midway through stubs that check the types the loop body assumed. Code pages are never writable and executable at once.

**Continuations.** Frames live in heap-allocated segments. Capturing a continuation copies nothing: the part of the segment below the current frame now belongs to the continuation object, and execution goes on above it. Returning into a continuation copies back its topmost frame and splits off the rest, so the original stays intact for another visit. Stack overflow captures the old segment as a one-shot continuation, and coming back just switches segments. `call/1cc` offers the one-shot kind to programs.

**Collector.** Allocation never collects, it only asks for a collection at the next safepoint (procedure entry or loop header), so C code holds plain pointers. Survivors of the nursery move to 32 KiB blocks of 128-byte lines and are bump-allocated into runs of free lines. A write barrier remembers old objects that were written to. A major collection marks from the roots; blocks that were left less than a quarter full are closed to allocation and emptied by the next one.

**Numbers.** Multiplication goes from schoolbook through Karatsuba and Toom-3 to a transform over the prime 2^64 - 2^32 + 1; division is Burnikel-Ziegler, square root is Zimmermann's recursive method and gcd is Lehmer's. Printing uses Schubfach with a power table that the program derives from its own bignums at first use. Reading uses exact rationals when the fast path does not apply.

## Tests

`make test` runs `tests/run.py`, which repeats the Scheme suites and the programs in five configurations: interpreter, JIT, JIT with every thirteenth guard forced to fail, JIT with a small nursery and heap verification, and no optimiser.

- `tests/r7rs`: conformance checks by section of the report; `tests/hygiene.scm`, `tests/control.scm` (tail space, coroutines, re-entered continuations), `tests/gc.scm`, `tests/srfi.scm`.
- `tests/arith.py`: about 360,000 random cases compared with Python integers, fractions and floats, including products and quotients up to 300,000 bits, halfway decimal strings and subnormals.
- `tests/fuzz.py`: random programs must print the same in every configuration and under GC stress; random text must give a datum that survives writing and reading, or a read error.
- `programs/`: twelve original programs with checked output, among them a relational interpreter in miniKanren that discovers a quine, a Prolog, a derivative-based regex matcher, an Earley parser that counts the Catalan numbers and a type inferencer. The same programs are also run through `--emit-c`.

The conformance suites and programs also run under AddressSanitizer and UndefinedBehaviorSanitizer.

## Benchmarks

`make bench`, best of three, wall time including process start, on a Xeon E5-1680 v2 at 3.0 GHz with other work running. An empty C program takes 0.07 s by the same measure, of which Quillwort adds about 6 ms. Sources are in `tests/bench`; the Python versions use the same algorithms with ordinary lists and loops.

| program | JIT | interpreter | python3 |
| --- | ---: | ---: | ---: |
| fib | 0.16 s | 0.46 s | 0.87 s |
| mandel | 0.19 s | 1.63 s | 2.54 s |
| nbody | 0.23 s | 1.07 s | 2.48 s |
| queens | 0.10 s | 0.16 s | 0.37 s |
| sieve | 0.33 s | 0.68 s | 2.26 s |
| strings | 0.43 s | 0.47 s | 0.49 s |

`strings` spends its time in C allocation and formatting, so compiling it buys nothing.

## Limitations

- The native tier is x86-64 only; arm64 runs the interpreter. Register allocation never splits a live range, and a value that lives across a Scheme call is always in memory.
- Returning into native code through a branch that had never run when it was compiled costs one deoptimisation per frame, so the first unwind of a very deep recursion is slow. Native code that is thrown away is not reclaimed.
- Every nursery survivor is promoted at once; there is no ageing. Old objects are remembered whole, so storing into a large vector after a collection rescans all of it.
- Calls to procedures defined at top level always go through their cell; nothing is inlined across top-level definitions except library primitives.
- `--emit-c` writes bytecode and constants as C data. The program needs `libquillwort.a` from the same build, and `eval` in it sees only the standard environment.
- The debugger turns the JIT and the optimiser off and steps at calls.
- Quoted circular literals in source code are rejected (circular data from `read` works). Structures nested more than 20,000 deep through `car` print as `...`. `char-ready?` always answers true. Records, procedures and hash tables have no external representation that can be read back.
- Syntax nested more than a few thousand levels, procedures with more than 200 parameters, calls with more than 250 written arguments and stack use beyond 1 GiB raise errors.
- SRFI 13 covers the commonly used procedures, mostly without optional ranges.

## License

MIT

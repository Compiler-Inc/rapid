# one/: the single path from Swift source to an arm64 object

    source -> syntax tree -> expansion -> declarations -> type check -> typed tree (.tt) -> IR (.ir) -> object

Every stage takes any Swift. `one/` is the sole compilation path: what a stage cannot do yet it refuses cleanly, with
the reason, rather than guessing or falling back to a legacy path.

## Where to look

| Header | What it says |
| --- | --- |
| `one.h` | memory and its two lifetimes, refusals, capabilities, the module and the context of a file |
| `ty.h`, `dcl.h` | types, signatures, conformances; one record for every declaration, wherever it comes from |
| `expand.h` | the order of everything that rewrites a syntax tree |
| `tq.h` | what the type checker answers |
| `tt.h`, `tt_nodes.def` | the typed tree: all decisions of the language are made |
| `tl.h` | how a type is held, and the signature of every function |
| `ir.h`, `ir_ops.def`, `builtins.def` | the IR, its builder, its ownership rules |
| `ir_opt*.c` | SSA optimization passes (`-O` / `-Osize`) and supporting analyses |
| `lw.h` | from typed tree to IR: one handler for each node |
| `one_abi.h` | registers and stack |
| `sym.h`, `sym_rt.h` | names, linkage, the records of the runtime |
| `rq.h` | functions and records that something else needs: asked for by key, made once |
| `em.h` | from IR to instructions: one handler for each op |
| `gate.h` | the checks before an object may exist |
| `pipe.h` | the entry, the four modes, the report |
| `cbody.h` | bodies of C functions that headers define |
| `ck.h` | semantic, access/resilience, conformance, override, selector, and availability checks |
| `own.h` | lifetime dependence and ownership rules |
| `race.h` | concurrency, `Sendable`, and actor-isolation checks |
| `mx.h` | macro expansion host and protocol |
| `written.h` | written-type checks |
| `dbg.h` | debug info |
| `module_image.h`, `smod_file.h` | strict module-image and `.swiftmodule` readers/writers |

The headers are the contract between the stages. A new line at the end of a group or a new function is cheap; a new
meaning has to change every user in the same commit.

## Refusing

    return one_refuse(cx, ONE_LOWER, ONE_WHY_UNSUPPORTED, ONE_CAP_PACKS, e->loc, "a pack inside a closure");

`why` says who has to do something: TODO, somebody writes the handler; CLOSED, it is written but not proven yet; UNKNOWN, a
fact is missing; UNSUPPORTED, it is known not to work; SOURCE, the program is wrong; BUG, a promise between stages is
broken. Every handler starts with `one_use`, which notes the capability and refuses if it is closed. The capabilities
are in `one_caps.def`; one is opened when its programs run like those of the stock compiler.

## Stubs

Each function of each header has a weak stub in one of the `*_stubs.c` files, so everything links from the first day. To
write a function, define it in your own file. Its stub then disappears from the program; do not edit the stub files.
Two strong definitions of one function do not link. A new function in a header gets its stub in the same commit.

`one_test stubs` prints the functions that are still open.

## Building and testing

    make -j8                          the compiler; new files here are found without editing the Makefile
    make -j8 SAN=1 one_test           the runner and the tests, with the address and undefined behaviour sanitizers
                                      (also builds and runs the four pure-C23 formal proof checkers:
                                      tests/one/proof_ownership/, tests/one/proof_ir_opt/,
                                      tests/one/proof_build_cache/, and tests/one/proof_machine/)
    build/san/one_test unit P01       the unit tests of a package; without a name, all
    build/san/one_test tt f.tt        read, verify, print; the same for ir
    build/san/one_test tt-to-ir f.tt  lower and print

The other commands are at the top of `tests/one_test.c`. A unit test is a program `tests/one/<package>/test_*.c` with a
`main` of its own and `tests/one/P01/check.h`; with a `main.c` in the folder all its `.c` files are one program. It runs
without arguments from the top folder. `without.txt` beside it names the sources whose place its own stand-ins take.
Without an SDK image the library comes from `tests/one/prelude.swift`.

`tests/one/P01` has seven hard cases, each as Swift, typed tree and IR, written by hand after what the stock compiler does:
start there to see what the text forms look like.

## Rules

- C23, without warnings under `-std=c23 -Wall -Wextra -Werror -Wpedantic -Wmissing-prototypes`.
- No fixed limits: `ONE_VEC` and arenas. Linear time, hashed lookups.
- Nothing global that can change: several files are compiled in one process.
- No name of a type, module or program is treated in a special way, except those in `DCL_KNOWN` (`dcl.h`).

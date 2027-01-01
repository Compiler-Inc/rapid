#!/usr/bin/env python3
"""Compares the messages of pattern_check.c with swiftc on random switches and catches.

usage: pattern_check_diff.py PROGRAM [--count N] [--seed N] [--batch N] [--swift6] [--big] [--limit N] [--work DIR]
PROGRAM is the built tests/test_pattern_check.c. Every batch is one Swift file with one function per line.
First `swiftc -typecheck` is compared for all of them, then `swiftc -emit-silgen` for those without errors,
because only that step gives the "will never be executed" warnings.
"""
import argparse
import os
import random
import re
import subprocess
import sys

KNOWN = re.compile(
    r"switch must be exhaustive|switch covers known cases|statement body must have at least one"
    r"|add missing case|handle unknown values using|add a default clause|remove '@unknown'"
    r"|is already handled by previous pattern|first occurrence of identical literal"
    r"|(case|default) will never be executed|unable to check that this switch")
LINE = re.compile(r"^[^ ]*?:?(\d+):(\d+): (error|warning|note): (.*)$")

PRELUDE = """import Foundation
class C {}
class D: C {}
struct Er: Error {}
enum Never0 {}
@objc enum Raw: Int { case p, q }
func h() -> Bool { true }
func g() {}
func th() throws {}
"""


class Type:
    def __init__(self, ident, swift, shape, **more):
        self.id, self.swift, self.shape = ident, swift, shape
        self.elems = more.get("elems", [])      # tuple: (label, type)
        self.wrapped = more.get("wrapped")
        self.cases = more.get("cases", [])      # (name, unavailable, [(label, type)])
        self.open, self.any_raw = more.get("open", False), more.get("any_raw", False)

    def describe(self):
        def elems(items):
            return "".join(" %s %d" % (label or "-", t.id) for label, t in items)
        head = "type %d " % self.id
        if self.shape == "optional":
            return head + "optional %d\n" % self.wrapped.id
        if self.shape == "tuple":
            return head + "tuple %d%s\n" % (len(self.elems), elems(self.elems))
        if self.shape == "enum":
            return head + "enum %d %d %d%s\n" % (self.open, self.any_raw, len(self.cases), "".join(
                " %s %d %d%s" % (n, u, len(p), elems(p)) for n, u, p in self.cases))
        return head + self.shape + "\n"


class World:
    """The types of one batch and the text that describes them for both programs."""

    def __init__(self, rng):
        self.rng, self.types, self.by_name, self.decls = rng, [], {}, []
        self.int = self.add("Int", "other")
        self.bool = self.add("Bool", "bool")
        self.any = self.add("Any", "other")
        self.c, self.d = self.add("C", "other"), self.add("D", "other")
        self.empty = self.add("Never0", "enum")
        self.raw = self.add("Raw", "enum", cases=[("p", 0, []), ("q", 0, [])], any_raw=True)
        self.lib = self.add("ProcessInfo.ThermalState", "enum", open=True,
                            cases=[(n, 0, []) for n in ("nominal", "fair", "serious", "critical")])
        self.void = self.tuple([])
        self.error = self.add("any Error", "other")
        self.er = self.add("Er", "other")
        self.simple = [self.enum(n, False) for n in (1, 2, 3)]
        self.rich = [self.enum(rng.randint(2, 4), True) for _ in range(8)]
        self.errors = [self.enum(rng.randint(1, 3), True, ": Error") for _ in range(2)]

    def add(self, swift, shape, **more):
        if swift not in self.by_name:
            self.by_name[swift] = Type(len(self.types), swift, shape, **more)
            self.types.append(self.by_name[swift])
        return self.by_name[swift]

    def tuple(self, elems):
        text = "(%s)" % ", ".join((label + ": " if label else "") + t.swift for label, t in elems)
        return self.add(text, "tuple", elems=elems)

    def optional(self, wrapped):
        return self.add(wrapped.swift + "?", "optional", wrapped=wrapped)

    def enum(self, count, with_payload, inherits=""):
        rng, name = self.rng, "E%d" % len(self.types)
        cases = []
        for i in range(count):
            payload = []
            if with_payload and rng.random() < 0.55:
                for j in range(rng.choice((1, 1, 1, 2, 2, 3))):
                    payload.append((rng.choice(("", "", "l%d" % j)), self.any_type(1)))
            cases.append(("abcdef"[i], int(count > 2 and not payload and rng.random() < 0.08), payload))
        made = self.add(name, "enum", cases=cases)
        text = "; ".join("%scase %s%s" % ("@available(*, unavailable) " if u else "", n, "(%s)" % ", ".join(
            (label + ": " if label else "") + t.swift for label, t in p) if p else "") for n, u, p in cases)
        self.decls.append("enum %s%s { %s }" % (name, inherits, text))
        return made

    def any_type(self, depth):
        rng = self.rng
        pool = [self.bool, self.bool, self.int, self.empty, self.void, self.c, self.d, self.any, self.lib, self.raw]
        weights = [6, 6, 3, 0.4, 0.5, 0.7, 0.7, 0.4, 0.8, 0.6]
        if hasattr(self, "simple"):
            pool, weights = pool + self.simple, weights + [2, 5, 6]
        if hasattr(self, "rich"):
            pool, weights = pool + self.rich, weights + [1.5] * len(self.rich)
        roll = rng.random()
        if depth > 0 and roll < 0.18:
            return self.optional(self.any_type(depth - 1))
        if depth > 0 and roll < 0.5:
            count = rng.choice((2, 2, 2, 3))
            return self.tuple([(rng.choice(("", "", "", "x%d" % i)), self.any_type(depth - 1)) for i in range(count)])
        return rng.choices(pool, weights)[0]

    def always_casts(self, a, b):
        return a is b or b is self.any or (a is self.d and b is self.c)

    def describe(self):
        text = "".join(t.describe() for t in self.types)
        text += "".join("name %d %s\n" % (t.id, t.swift) for t in self.types)
        for a in self.types:
            text += "".join("casts %d %d\n" % (a.id, b.id) for b in (self.any, self.c)
                            if a is not b and self.always_casts(a, b))
        return text


TOP_DEPTH = 4
INTS = ("0", "1", "2", "0x1", "-1", "1_0", "10", "0xA")


class Patterns:
    """Random patterns: returns (Swift text, text for the test program)."""

    def __init__(self, world):
        self.w, self.rng = world, world.rng

    def anything(self, t):
        return "_", "_ %d" % t.id

    def cast(self, t):
        targets = {self.w.c: [self.w.d, self.w.c], self.w.d: [self.w.c], self.w.any: [self.w.d, self.w.bool, self.w.any]}
        to = self.rng.choice(targets.get(t, [t]))
        return "is " + to.swift, "i %d %d _ %d" % (t.id, to.id, to.id)

    def parts(self, elems, depth):
        texts, codes = [], []
        labels = self.rng.random() < 0.5 or (len(elems) == 1 and elems[0][1].shape == "tuple")
        for label, t in elems:
            text, code = self.make(t, depth - 1)
            texts.append((label + ": " if label and labels else "") + text)
            codes.append(code)
        return "(%s)" % ", ".join(texts), "".join(" " + c for c in codes)

    def enum(self, t, depth):
        choices = [i for i, c in enumerate(t.cases) if not c[1]]
        if not choices:
            return self.anything(t)
        index = self.rng.choice(choices)
        name, _, payload = t.cases[index]
        head = "c %d %d %d" % (t.id, index, len(payload))
        if not payload or self.rng.random() < 0.25:
            return "." + name, head + "".join(" _ %d" % p.id for _, p in payload)
        text, codes = self.parts(payload, depth)
        return ".%s%s" % (name, text), head + codes

    def optional(self, t, depth):
        if self.rng.random() < 0.35:
            return self.rng.choice(("nil", ".none")), "c %d 0 0" % t.id
        text, code = self.make(t.wrapped, depth - 1)
        if self.rng.random() < 0.6 and not text.startswith("is ") and not text.startswith("-"):
            return text + "?", "q %d %s" % (t.id, code)
        return ".some(%s)" % text, "c %d 1 1 %s" % (t.id, code)

    def make(self, t, depth):
        rng = self.rng
        if depth <= 0 or rng.random() < (0.03 if depth == TOP_DEPTH else 0.35):
            return self.anything(t)
        if t.shape == "other" or rng.random() < 0.02:
            if t is self.w.int and rng.random() < 0.9:
                lit = rng.choice(INTS)
                return lit, "e %d %s" % (t.id, lit)
            if t in (self.w.c, self.w.d, self.w.any) or (t.shape in ("bool", "enum") and t.cases != []):
                return self.cast(t)
            return self.anything(t)
        if t.shape == "bool":
            value = rng.random() < 0.5
            return "true" if value else "false", "b %d %d" % (t.id, value)
        if t.shape == "tuple":
            text, codes = self.parts(t.elems, depth)
            return text, "t %d %d%s" % (t.id, len(t.elems), codes)
        return self.enum(t, depth) if t.shape == "enum" else self.optional(t, depth)


def make_switch(world, number, line, swift6):
    rng, patterns = world.rng, Patterns(world)
    t = world.any_type(2)
    text = "func f%d(_ e: %s) { " % (number, t.swift)
    job = "job switch %d %d %d %d\n" % (t.id, swift6, line, len(text) + 1)
    text += "switch e {"
    last = rng.choices(("", "default", "@unknown default"), (6, 3, 1))[0]
    count = rng.choice((1, 2, 3, 4, 5, 6, 8, 10)) if rng.random() < 0.96 else 0
    for _ in range(count):
        text += " " if text.endswith("{") else "; "
        keyword = len(text) + 1
        text += "case "
        for i in range(rng.choice((1, 1, 1, 1, 2, 3))):
            text += ", " if i else ""
            pattern, code = patterns.make(t, TOP_DEPTH)
            where = rng.random() < 0.1
            job += "clause %d %d %d %s %s\n" % (line, keyword, len(text) + 1, "w" if where else "-", code)
            text += pattern + (" where h()" if where else "")
        text += ": g()"
    if last:
        text += " " if text.endswith("{") else "; "
        keyword = len(text) + 1 + last.index("default")
        text += last + ": g()"
        job += "clause %d %d %d %s _ %d\n" % (line, keyword, keyword, "du" if "@" in last else "d", t.id)
    return text + " } }", job + "end\n"


def make_catch(world, number, line):
    rng, patterns, error = world.rng, Patterns(world), world.error
    text = "func f%d() throws { do { try th() }" % number
    job = "job catch %d 0 %d 1\n" % (error.id, line)
    for _ in range(rng.randint(1, 5)):
        text += " "
        keyword = len(text) + 1
        text += "catch"
        for i in range(rng.choice((1, 1, 1, 2, 3))):
            roll = rng.random()
            flags, start = "-", len(text) + 2
            if roll < 0.1:
                pattern, code = "_", "_ %d" % error.id
            elif roll < 0.18 and i == 0:
                job += "clause %d %d %d d _ %d\n" % (line, keyword, keyword, error.id)
                break
            elif roll < 0.4:
                to = rng.choice([world.er] + world.errors)
                pattern, code = "is " + to.swift, "i %d %d _ %d" % (error.id, to.id, to.id)
            else:
                to = rng.choice(world.errors)
                pattern, code = patterns.enum(to, 3)
                if not pattern.startswith("."):
                    pattern, code = "is " + to.swift, "_ %d" % to.id
                else:
                    pattern = to.swift + pattern
                code = "i %d %d %s" % (error.id, to.id, code)
            if rng.random() < 0.12:
                flags = "w"
            text += (", " if i else " ") + pattern + (" where h()" if flags == "w" else "")
            job += "clause %d %d %d %s %s\n" % (line, keyword, start + (1 if i else 0), flags, code)
        text += " { g() }"
    return text + " }", job + "end\n"


def messages(output, late):
    """line -> messages, in the order given."""
    found = {}
    for raw in output.split("\n"):
        is_late = raw.startswith("late ")
        match = LINE.match(raw[5:] if is_late else raw)
        if not match:
            if raw.startswith("refused"):
                found.setdefault(-1, []).append(raw)
            continue
        if KNOWN.search(match[4]) and (late or not is_late):
            found.setdefault(int(match[1]), []).append((int(match[2]), match[3], match[4]))
    return found


def swiftc(args, path, stage):
    command = ["swiftc", "-diagnostic-style=llvm", "-swift-version", "6" if args.swift6 else "5"] + stage + [path]
    if args.limit:
        command += ["-Xfrontend", "-switch-checking-invocation-threshold=" + args.limit]
    done = subprocess.run(command, capture_output=True, text=True, timeout=300)
    others = [l for l in done.stderr.split("\n") if ": error:" in l and not KNOWN.search(l)]
    return done.stderr, others


def compare(what, functions, ours, theirs, sort):
    bad = 0
    for line, text in functions:
        a, b = ours.get(line, []), theirs.get(line, [])
        if sort:  # the two steps of swiftc print in their own order
            a, b = sorted(a), sorted(b)
        if a == b:
            continue
        bad += 1
        print("DIFF in %s: %s" % (what, text))
        for m in a:
            print("   %s ours   %s" % (" " if m in b else "*", m))
        for m in b:
            print("   %s swiftc %s" % (" " if m in a else "*", m))
    return bad


def make_big(world, number, line, rows):
    """A switch over a tuple; rows hold case numbers, None for `_`."""
    ten, size = world.by_name["Ten"], len(rows[0])
    t = world.tuple([("", ten)] * size)
    text = "func f%d(_ e: %s) { " % (number, t.swift)
    job = "job switch %d 0 %d %d\n" % (t.id, line, len(text) + 1)
    text += "switch e {"
    for row in rows:
        text += "; " if text[-1] == ")" else " "
        job += "clause %d %d %d - t %d %d%s\n" % (line, len(text) + 1, len(text) + 6, t.id, size, "".join(
            " _ %d" % ten.id if i is None else " c %d %d 0" % (ten.id, i) for i in row))
        text += "case (%s): g()" % ", ".join("_" if i is None else ".c%d" % i for i in row)
    return text + " } }", job + "end\n"


def big_tables(rng):
    """Tables that take many steps; swiftc needs minutes for some others, like four rows of `(.c0, ... , .c0)`."""
    def axes(size, count):
        return [[0 if i == j else None for i in range(size)] for j in range(count)]

    def some(size, count, share):
        return [[rng.randrange(10) if rng.random() < share else None for _ in range(size)] for _ in range(count)]
    cube = [[i // 100, i // 10 % 10, i % 10] for i in range(1000)]
    return [[[i] * 6 for i in range(2)], [[i] * 6 for i in range(3)], axes(6, 3), axes(6, 4), cube, cube[:990],
            [r[1:] for r in cube[:97]], some(6, 400, 0.67), some(3, 10, 1), some(3, 40, 1), some(3, 30, 0.6),
            some(3, 60, 0.7), some(3, 200, 0.8), some(4, 8, 0.6), some(4, 12, 0.6)]


def make_functions(args, world, first, count):
    rng, made = world.rng, []
    if args.big:
        return [make_big(world, i, first + i, rows) for i, rows in enumerate(big_tables(rng))]
    for i in range(count):
        if rng.random() < 0.12:
            made.append(make_catch(world, i, first + i))
        else:
            made.append(make_switch(world, i, first + i, args.swift6))
    return made


def run_batch(args, seed, count, totals):
    world = World(random.Random(seed))
    if args.big:
        world.add("Ten", "enum", cases=[("c%d" % i, 0, []) for i in range(10)])
        world.decls.append("enum Ten { case %s }" % ", ".join("c%d" % i for i in range(10)))
    base = os.path.join(args.work, "batch%d" % seed)
    head = PRELUDE + "\n".join(world.decls) + "\n"
    first = head.count("\n") + 1
    made = make_functions(args, world, first, count)
    functions = [(first + i, text) for i, (text, _) in enumerate(made)]
    jobs = [job for _, job in made]
    with open(base + ".txt", "w") as f:
        f.write(world.describe() + "".join(jobs))
    with open(base + ".swift", "w") as f:
        f.write(head + "\n".join(t for _, t in functions) + "\n")

    done = subprocess.run([args.program, base + ".txt"], capture_output=True, text=True, timeout=300)
    if done.returncode or done.stderr:
        sys.exit("the test program failed on %s.txt: %s" % (base, done.stderr[-2000:]))
    output, others = swiftc(args, base + ".swift", ["-typecheck"])
    if others:
        sys.exit("the generator made wrong Swift:\n" + "\n".join(others[:5]))
    ours, theirs = messages(done.stdout, False), messages(output, True)
    bad = compare("typecheck", functions, ours, theirs, False)
    totals["refused"] += len(ours.get(-1, []))

    clean = {n for n, _ in functions if not any(m[1] == "error" for m in ours.get(n, []) + theirs.get(n, []))}
    with open(base + "_ok.swift", "w") as f:
        f.write(head + "\n".join(t if n in clean else "" for n, t in functions) + "\n")
    output, others = swiftc(args, base + "_ok.swift", ["-emit-silgen", "-o", "/dev/null"])
    if others:
        sys.exit("swiftc failed on %s_ok.swift:\n%s" % (base, "\n".join(others[:5])))
    late = compare("silgen", [f for f in functions if f[0] in clean], messages(done.stdout, True),
                   messages(output, True), True)

    totals["jobs"] += len(functions)
    totals["clean"] += len(clean)
    totals["bad"] += bad + late
    totals["messages"] += sum(map(len, theirs.values()))
    totals["late"] += output.count("will never be executed")
    if not bad and not late:
        for end in (".txt", ".swift", "_ok.swift"):
            os.remove(base + end)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("program")
    parser.add_argument("--count", type=int, default=1500)
    parser.add_argument("--batch", type=int, default=250)
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--swift6", action="store_true")
    parser.add_argument("--big", action="store_true", help="a few tables of many rows instead of random switches")
    parser.add_argument("--limit", help="steps after which swiftc gives up; build PROGRAM with -DMAX_SUBTRACTIONS=LIMIT")
    parser.add_argument("--work", default="pattern_check_work")
    args = parser.parse_args()
    args.program = os.path.abspath(args.program)
    os.makedirs(args.work, exist_ok=True)
    totals = dict.fromkeys(("jobs", "clean", "messages", "late", "refused", "bad"), 0)
    if args.big:
        run_batch(args, args.seed, 0, totals)
    while totals["jobs"] < args.count and not args.big:
        run_batch(args, args.seed + totals["jobs"] // args.batch, args.batch, totals)
    print("%(jobs)d switches and catches, %(clean)d without errors, %(messages)d messages of swiftc -typecheck, "
          "%(late)d 'will never be executed', %(refused)d refused, %(bad)d differences" % totals)
    return totals["bad"] != 0


if __name__ == "__main__":
    sys.exit(main())

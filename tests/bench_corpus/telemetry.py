"""Resolve static call sites and attribute sampled instruction addresses."""

import bisect
import re
from collections import Counter, defaultdict
from dataclasses import dataclass, field


INSTRUCTION = re.compile(r"^([0-9a-fA-F]{8,})\s+(\S+)\s*(.*)$")
STUB = re.compile(r";\s*(?:symbol stub for:\s*)?([_$]\S*)")
STACK = re.compile(r"\[\s*(?:sp|x29|fp)\s*[,\]]")
FRAME_PAIR = re.compile(r"(?:x29|fp),\s*(?:x30|lr),")
LOAD = re.compile(r"ld(?:u?r(?:b|h|sb|sh|sw)?|p|psw|np)$")
STORE = re.compile(r"st(?:u?r[bh]?|p|np)$")


@dataclass
class Counts:
    address: int = 0
    instructions: int = 0
    calls: Counter = field(default_factory=Counter)
    indirect: int = 0
    stores: int = 0
    loads: int = 0

    def observe(self, op, operands):
        self.instructions += 1
        if op == "bl":
            stub = STUB.search(operands)
            symbol = stub.group(1) if stub else operands.split()[0]
            self.calls[symbol] += 1
        elif op == "blr":
            self.indirect += 1
        elif STACK.search(operands) and not FRAME_PAIR.match(operands):
            if STORE.fullmatch(op):
                self.stores += 1
            elif LOAD.fullmatch(op):
                self.loads += 1

    def report(self, names):
        arc = Counter()
        for symbol, count in self.calls.items():
            name = symbol.lstrip("_")
            if name.startswith("swift_bridgeObject"):
                arc["bridge"] += count
            elif name in ("swift_retain", "swift_retain_n"):
                arc["retain"] += count
            elif name in ("swift_release", "swift_release_n"):
                arc["release"] += count
        return {
            "instructions": self.instructions,
            "bl": sum(self.calls.values()), "blr": self.indirect,
            "retain": arc["retain"], "release": arc["release"], "bridge": arc["bridge"],
            "stores": self.stores, "loads": self.loads,
            "stack_pct": 100 * (self.stores + self.loads) / self.instructions,
            "top": [[names[s], n] for s, n in self.calls.most_common(5)],
        }


def metadata_accessors(instructions, nm):
    # Local type accessors lose their labels at link time. Recognize the
    # six-instruction stub in em_meta.c and recover its type reference.
    types = {}
    for address, description in re.findall(r"^([0-9a-f]+) \w _symbolic (.+)$", nm, re.M):
        template, *refs = description.split()
        for ref in refs:
            template = template.replace("_____", ref, 1)
        types[int(address, 16)] = template

    labels = {}
    for i, (_, opcode, operand) in enumerate(instructions):
        if opcode != "b" or operand != "___rapidc_instantiate_concrete_type" or i < 5:
            continue
        group = instructions[i - 5:i]
        if [op for _, op, _ in group] != ["adrp", "add", "adrp", "add", "mov"]:
            continue
        page = re.search(r";\s*(0x[0-9a-f]+)", group[2][2])
        offset = re.match(r"x1, x1, #(0x[0-9a-f]+|\d+)", group[3][2])
        if page and offset:
            address = int(page[1], 16) + int(offset[1], 0)
            if address in types:
                labels[group[0][0]] = "_$s" + types[address] + "Ma"
    return labels


def disassemble(text, nm=""):
    """Handle named branches, numeric local targets, and annotated import stubs."""
    functions = defaultdict(Counts)
    labels = {}
    instructions = []
    pending = None
    for line in text.splitlines():
        if line.startswith(("_", "$")) and line.endswith(":"):
            pending = line[:-1]
            continue
        match = INSTRUCTION.match(line)
        if match:
            address = int(match[1], 16)
            instructions.append((address, match[2], match[3]))
            if pending:
                labels[address] = pending
                pending = None

    for address, name in metadata_accessors(instructions, nm).items():
        labels.setdefault(address, name)
    current = None
    for address, op, operands in instructions:
        if address in labels:
            current = labels[address]
            functions[current].address = address
        if current:
            functions[current].observe(op, operands)
    if not functions:
        raise ValueError("otool produced no labeled instructions")
    total = Counts()
    for counts in functions.values():
        resolved = Counter()
        for name, n in counts.calls.items():
            if name.startswith("0x"):
                name = labels.get(int(name, 16), name)
            resolved[name] += n
        counts.calls = resolved
        total.calls.update(resolved)
        total.instructions += counts.instructions
        total.indirect += counts.indirect
        total.loads += counts.loads
        total.stores += counts.stores
    return functions, total


def symbol_map(nm, functions):
    # The extra sampler object can move text. Use its executable's addresses,
    # then look up counts by name in the original, uninstrumented executable.
    starts = {}
    for line in nm.splitlines():
        parts = line.split(maxsplit=2)
        if len(parts) == 3 and parts[1] in ("t", "T") and parts[2] in functions:
            starts[parts[2]] = int(parts[0], 16)
    # Unlabeled accessors stay at the same offset from the preceding symbol
    # because both executables link exactly the same benchmark object.
    found = []
    shift = None
    for name, stats in functions.items():
        if name in starts:
            shift = starts[name] - stats.address
        if shift is not None:
            found.append((stats.address + shift, name))
    if not found:
        raise ValueError("sampled executable has no matching text symbols")
    found.sort()
    return [address for address, _ in found], [name for _, name in found]


def attribute(stderr, symbols, functions):
    addresses, names = symbols
    hits = Counter()
    pcs = re.findall(rb"^pc ([a-f0-9]+)$", stderr, re.MULTILINE)
    for address in pcs:
        pc = int(address, 16)
        i = bisect.bisect_right(addresses, pc) - 1
        if i >= 0 and pc - addresses[i] < 4 * functions[names[i]].instructions:
            hits[names[i]] += 1
    return hits, len(pcs)


def demangle(symbols, command):
    names = {s: s.removeprefix("_") for s in symbols}
    cpp = sorted(s for s in names if s.startswith("_Z"))
    if cpp:
        data = ("\n".join(cpp) + "\n").encode()
        pretty = command(["c++filt", "-p"], data).decode().splitlines()
        if len(pretty) != len(cpp):
            raise ValueError("unexpected number of runtime symbols")
        names.update(zip(cpp, pretty))
    groups = defaultdict(list)
    for raw in sorted(names):
        symbol = raw.split("__ipo_", 1)[0]
        suffix = "" if symbol == raw else " [specialized]"
        prefix = ""
        helper = re.fullmatch(r"_one_vo_([rdc])_(.+)H", raw)
        if helper:
            prefix = {"r": "retain ", "d": "destroy ", "c": "copy "}[helper[1]]
            symbol = "_$s" + helper[2] + "D"
        if symbol.startswith(("_$s", "$s", "_$S", "$S")):
            # Simplified witness names drop the protocol, making unrelated
            # conformances indistinguishable in the call table.
            groups[symbol.endswith("Wl")].append((raw, symbol, prefix, suffix))

    for witness, entries in groups.items():
        data = "".join(item[1] + "\n" for item in entries).encode()
        args = ["xcrun", "swift-demangle", "--compact"]
        if not witness:
            args.append("--simplified")
        pretty = command(args, data).decode().splitlines()
        if len(pretty) != len(entries):
            raise ValueError("unexpected number of demangled names")
        for (raw, symbol, prefix, suffix), name in zip(entries, pretty):
            if witness:
                name = name.replace("lazy protocol witness table accessor for type ", "witness ")
                name = re.sub(r" and conformance .*? : ", " for ", name)
                name = name.replace(" in Swift", "").replace("Swift.", "").replace("Main.", "")
            names[raw] = prefix + name + suffix
    return names


def profile(binary, sampled, command, execute):
    listing = command(["otool", "-tv", binary]).decode()
    functions, total = disassemble(listing, command(["nm", "-n", binary]).decode())
    symbols = symbol_map(command(["nm", "-n", sampled]).decode(), functions)
    hits = Counter()
    observations = 0
    external = Counter()
    # Short or library-heavy workloads may need more than one pass.
    for _ in range(8):
        stderr = execute(sampled)
        counts, seen = attribute(stderr, symbols, functions)
        external.update(s.decode() for s in re.findall(rb"^external (.+)$", stderr, re.MULTILINE))
        hits.update(counts)
        observations += seen
        if sum(hits.values()) >= 80:
            break
    if not hits:
        raise ValueError("no samples in generated text")
    hottest, count = hits.most_common(1)[0]
    hot = functions[hottest]
    symbols = {hottest}
    for stats in (total, hot):
        symbols.update(s for s, _ in stats.calls.most_common(5))
    libraries = external.most_common(3)
    symbols.update(s for s, _ in libraries)
    names = demangle(symbols, command)
    return {
        "function": names[hottest], "symbol": hottest,
        "hits": count, "in_program": sum(hits.values()),
        "samples": observations + sum(external.values()),
        "external": sum(external.values()), "libraries": [[names[s], n] for s, n in libraries],
        "hot": hot.report(names), "all": total.report(names),
    }

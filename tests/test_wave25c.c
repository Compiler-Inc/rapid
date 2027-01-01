/*
 * Wave-25C native arm64 Swift 6.4.4 ABI verification harness.
 * Tests:
 *   1. Generic classes: final class Box<T>, class Node<T> (with deinit ARC release of T via VWT destroy)
 *   2. Generic enums with associated values: Either<L, R>, LoadState<T>, Maybe<T>
 *   3. Multi-conformance where constraints: pick<T: Equatable & Comparable>,
 *      SortedSet<T: Hashable & Comparable>, combine<T: Alpha & Beta>
 *   4. Conditional conformances: extension Box: Equatable where T: Equatable,
 *      extension Pair: Equatable where A: Equatable, B: Equatable,
 *      extension Wrapped: Equatable where A: Equatable, B: Equatable
 */
#include "codegen_generics.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "CHECK FAILED line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)
#define COUNT(a) ((unsigned)(sizeof(a) / sizeof((a)[0])))

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    CHECK(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void check_validation(CgModule *mod) {
    const CgGenericClassField bad_cls[] = {{"x", CG_GENERIC_T0, true, false}};
    CHECK(!cg_emit_generic_class(mod, NULL));
    CgGenericClassDesc cd = {"Bad", 0, bad_cls, 1, true, NULL};
    CHECK(!cg_emit_generic_class(mod, &cd));
    cd.nparams = 3;
    CHECK(!cg_emit_generic_class(mod, &cd));
    cd.nparams = 1;
    cd.name = "Bad-Name";
    CHECK(!cg_emit_generic_class(mod, &cd));

    const CgGenericEnumCase bad_en[] = {{"a", true, CG_GENERIC_T1}};
    CgGenericEnumDesc ed = {"BadEnum", 1, bad_en, 1};
    CHECK(!cg_emit_generic_enum(mod, &ed));
    ed.nparams = 0;
    CHECK(!cg_emit_generic_enum(mod, &ed));

    const CgGenericField bad_st[] = {{"x", CG_GENERIC_T0, true}};
    const CgGenericRequirement bad_req[] = {{1, "_$sSQMp"}};
    CgGenericStructConstrainedDesc sd = {"BadSet", 1, bad_req, 1, bad_st, 1};
    CHECK(!cg_emit_generic_struct_constrained(mod, &sd));

    CgCondEquatableDesc eqd = {"BadPair", false, 1, bad_st, 1, {1}, 1};
    CHECK(!cg_emit_conditional_equatable(mod, &eqd));

    CHECK(!mod->header_emitted && mod->me.secs[mod->secs.text].len == 0);
}

/* Note: emit C deinit counters inside a small helper C file compiled with Driver. */
static void emit_module(const char *obj_path) {
    CgModule *mod = calloc(1, sizeof(*mod));
    CHECK(mod);
    cg_mod_init(mod, "Lab");
    check_validation(mod);

    /* 1. Generic classes: final class Box<T>, class Node<T> */
    const CgGenericClassField box_fields[] = {
        {"value", CG_GENERIC_T0, true, false}
    };
    CgGenericClassDesc box_cls = {
        .name = "Box",
        .nparams = 1,
        .fields = box_fields,
        .nfields = COUNT(box_fields),
        .is_final = true,
        .deinit_inc_global = "_g_box_deinit_count"
    };
    CHECK(cg_emit_generic_class(mod, &box_cls));
    CHECK(!cg_emit_generic_class(mod, &box_cls)); /* idempotency rejection */

    const CgGenericClassField node_fields[] = {
        {"value", CG_GENERIC_T0, true, false},
        {"next",  CG_GENERIC_T0, true, true}
    };
    CgGenericClassDesc node_cls = {
        .name = "Node",
        .nparams = 1,
        .fields = node_fields,
        .nfields = COUNT(node_fields),
        .is_final = false,
        .deinit_inc_global = "_g_node_deinit_count"
    };
    CHECK(cg_emit_generic_class(mod, &node_cls));

    /* 2. Generic enums with associated values */
    const CgGenericEnumCase either_cases[] = {
        {"left",  true,  CG_GENERIC_T0},
        {"right", true,  CG_GENERIC_T1}
    };
    CgGenericEnumDesc either_en = {
        .name = "Either",
        .nparams = 2,
        .cases = either_cases,
        .ncases = COUNT(either_cases)
    };
    CHECK(cg_emit_generic_enum(mod, &either_en));
    CHECK(!cg_emit_generic_enum(mod, &either_en));

    const CgGenericEnumCase load_cases[] = {
        {"loading", false, CG_GENERIC_T0},
        {"loaded",  true,  CG_GENERIC_T0},
        {"failed",  true,  CG_GENERIC_STRING}
    };
    CgGenericEnumDesc load_en = {
        .name = "LoadState",
        .nparams = 1,
        .cases = load_cases,
        .ncases = COUNT(load_cases)
    };
    CHECK(cg_emit_generic_enum(mod, &load_en));

    const CgGenericEnumCase maybe_cases[] = {
        {"empty", false, CG_GENERIC_T0},
        {"value", true,  CG_GENERIC_T0}
    };
    CgGenericEnumDesc maybe_en = {
        .name = "Maybe",
        .nparams = 1,
        .cases = maybe_cases,
        .ncases = COUNT(maybe_cases)
    };
    CHECK(cg_emit_generic_enum(mod, &maybe_en));

    /* 3. Multi-conformance where constraints */
    const CgGenericRequirement sorted_reqs[] = {
        {0, "_$sSLMp"}, /* Comparable (canonical first) */
        {0, "_$sSHMp"}  /* Hashable */
    };
    const CgGenericField sorted_fields[] = {
        {"items", CG_GENERIC_ARRAY_T0, true}
    };
    CgGenericStructConstrainedDesc sorted_desc = {
        .name = "SortedSet",
        .nparams = 1,
        .reqs = sorted_reqs,
        .nreqs = COUNT(sorted_reqs),
        .fields = sorted_fields,
        .nfields = COUNT(sorted_fields)
    };
    CHECK(cg_emit_generic_struct_constrained(mod, &sorted_desc));
    CHECK(cg_emit_generic_pick_fn(mod, "_ext_pick"));

    CgGenericSignature two_wt_sig = {2, 1, 2};
    CHECK(cg_emit_generic_two_witness_fn(mod, "_ext_combine", two_wt_sig,
                                         0, 0, 0, 0, 1, 0, 1));

    /* 4. Conditional conformances */
    const CgGenericField box_eq_fields[] = {
        {"value", CG_GENERIC_T0, true}
    };
    CgCondEquatableDesc box_eq = {
        .type_name = "Box",
        .is_class = true,
        .nparams = 1,
        .fields = box_eq_fields,
        .nfields = COUNT(box_eq_fields),
        .cond_param_indices = {0},
        .ncond = 1
    };
    CHECK(cg_emit_conditional_equatable(mod, &box_eq));

    const CgGenericField pair_fields[] = {
        {"first",  CG_GENERIC_T0, true},
        {"second", CG_GENERIC_T1, true}
    };
    CHECK(cg_emit_generic_struct(mod, "Pair", 2, pair_fields, COUNT(pair_fields)));
    CgCondEquatableDesc pair_eq = {
        .type_name = "Pair",
        .is_class = false,
        .nparams = 2,
        .fields = pair_fields,
        .nfields = COUNT(pair_fields),
        .cond_param_indices = {0, 1},
        .ncond = 2
    };
    CHECK(cg_emit_conditional_equatable(mod, &pair_eq));

    const CgGenericField wrapped_fields[] = {
        {"head", CG_GENERIC_OPTIONAL_T0, true},
        {"tail", CG_GENERIC_ARRAY_T1, true}
    };
    CHECK(cg_emit_generic_struct(mod, "Wrapped", 2, wrapped_fields, COUNT(wrapped_fields)));
    CgCondEquatableDesc wrapped_eq = {
        .type_name = "Wrapped",
        .is_class = false,
        .nparams = 2,
        .fields = wrapped_fields,
        .nfields = COUNT(wrapped_fields),
        .cond_param_indices = {0, 1},
        .ncond = 2
    };
    CHECK(cg_emit_conditional_equatable(mod, &wrapped_eq));

    CHECK(cg_mod_write_obj(mod, obj_path, CG_PLAT_MACOS));
    cg_mod_free(mod);
    free(mod);
}

static const char counters_c[] =
    "#include <stdint.h>\n"
    "int64_t g_box_deinit_count = 0;\n"
    "int64_t g_node_deinit_count = 0;\n"
    "int64_t get_box_deinits(void) { return g_box_deinit_count; }\n"
    "int64_t get_node_deinits(void) { return g_node_deinit_count; }\n"
    "void reset_deinits(void) { g_box_deinit_count = 0; g_node_deinit_count = 0; }\n";

static const char contracts_swift[] =
    "public protocol Alpha {\n"
    "    func alpha(_ x: Int) -> Int\n"
    "}\n"
    "public protocol Beta {\n"
    "    func beta(_ x: Int) -> Int\n"
    "}\n";

static const char lab_swift[] =
    "import Contracts\n"
    "public final class Box<T> {\n"
    "    public var value: T\n"
    "    public init(value: T) { self.value = value }\n"
    "    deinit {}\n"
    "}\n"
    "public class Node<T> {\n"
    "    public var value: T\n"
    "    public var next: Node<T>?\n"
    "    public init(value: T, next: Node<T>?) {\n"
    "        self.value = value\n"
    "        self.next = next\n"
    "    }\n"
    "    deinit {}\n"
    "}\n"
    "public enum Either<L, R> {\n"
    "    case left(L)\n"
    "    case right(R)\n"
    "}\n"
    "public enum LoadState<T> {\n"
    "    case loading\n"
    "    case loaded(T)\n"
    "    case failed(String)\n"
    "}\n"
    "public enum Maybe<T> {\n"
    "    case empty\n"
    "    case value(T)\n"
    "}\n"
    "public struct SortedSet<T: Hashable & Comparable> {\n"
    "    public var items: [T]\n"
    "    public init(items: [T]) { self.items = items }\n"
    "}\n"
    "public struct Pair<A, B> {\n"
    "    public var first: A\n"
    "    public var second: B\n"
    "    public init(first: A, second: B) {\n"
    "        self.first = first\n"
    "        self.second = second\n"
    "    }\n"
    "}\n"
    "public struct Wrapped<A, B> {\n"
    "    public var head: A?\n"
    "    public var tail: [B]\n"
    "    public init(head: A?, tail: [B]) {\n"
    "        self.head = head\n"
    "        self.tail = tail\n"
    "    }\n"
    "}\n"
    "extension Box: Equatable where T: Equatable {\n"
    "    public static func == (lhs: Box<T>, rhs: Box<T>) -> Bool { lhs.value == rhs.value }\n"
    "}\n"
    "extension Pair: Equatable where A: Equatable, B: Equatable {\n"
    "    public static func == (lhs: Pair<A, B>, rhs: Pair<A, B>) -> Bool {\n"
    "        lhs.first == rhs.first && lhs.second == rhs.second\n"
    "    }\n"
    "}\n"
    "extension Wrapped: Equatable where A: Equatable, B: Equatable {\n"
    "    public static func == (lhs: Wrapped<A, B>, rhs: Wrapped<A, B>) -> Bool {\n"
    "        lhs.head == rhs.head && lhs.tail == rhs.tail\n"
    "    }\n"
    "}\n"
    "@_silgen_name(\"ext_pick\")\n"
    "public func pick<T: Equatable & Comparable>(_ a: T, _ b: T) -> T {\n"
    "    return a == b ? a : (a < b ? b : a)\n"
    "}\n"
    "@_silgen_name(\"ext_combine\")\n"
    "public func combine<T: Alpha & Beta>(_ x: T, _ n: Int) -> Int {\n"
    "    return x.alpha(n) + x.beta(n)\n"
    "}\n";

static const char driver_swift[] =
    "import Contracts\n"
    "import Lab\n"
    "\n"
    "@_silgen_name(\"get_box_deinits\") func getBoxDeinits() -> Int64\n"
    "@_silgen_name(\"get_node_deinits\") func getNodeDeinits() -> Int64\n"
    "@_silgen_name(\"reset_deinits\") func resetDeinits()\n"
    "\n"
    "final class Counter { var live = 0 }\n"
    "final class Token: Equatable {\n"
    "    let counter: Counter\n"
    "    let id: Int\n"
    "    init(_ counter: Counter, _ id: Int) {\n"
    "        self.counter = counter\n"
    "        self.id = id\n"
    "        counter.live += 1\n"
    "    }\n"
    "    deinit { counter.live -= 1 }\n"
    "    static func == (lhs: Token, rhs: Token) -> Bool { lhs.id == rhs.id }\n"
    "}\n"
    "struct Ranked: Comparable {\n"
    "    let score: Int\n"
    "    let counter: Counter\n"
    "    static func == (l: Ranked, r: Ranked) -> Bool {\n"
    "        l.counter.live += 1\n"
    "        return l.score == r.score\n"
    "    }\n"
    "    static func < (l: Ranked, r: Ranked) -> Bool {\n"
    "        l.counter.live += 10\n"
    "        return l.score < r.score\n"
    "    }\n"
    "}\n"
    "struct Dual: Alpha, Beta {\n"
    "    let base: Int\n"
    "    func alpha(_ x: Int) -> Int { base + x * 2 }\n"
    "    func beta(_ x: Int) -> Int { base * 3 - x }\n"
    "}\n"
    "func metaPtr<T>(_ t: T.Type) -> UnsafeRawPointer {\n"
    "    unsafeBitCast(t, to: UnsafeRawPointer.self)\n"
    "}\n"
    "@inline(never) func genericEq<X: Equatable>(_ a: X, _ b: X) -> Bool { a == b }\n"
    "\n"
    "@inline(never) func testGenericClasses(_ counter: Counter, _ text: String, _ isGen: Bool) {\n"
    "    resetDeinits()\n"
    "    do {\n"
    "        let bi = Box(value: 42)\n"
    "        precondition(bi.value == 42)\n"
    "        bi.value = 99\n"
    "        precondition(bi.value == 99)\n"
    "        let bs = Box(value: text)\n"
    "        precondition(bs.value == text)\n"
    "        bs.value = text + \"!\"\n"
    "        precondition(bs.value == text + \"!\")\n"
    "        let bt = Box(value: Token(counter, 7))\n"
    "        withExtendedLifetime(bt) { precondition(counter.live == 1 && bt.value.id == 7) }\n"
    "        bt.value = Token(counter, 11)\n"
    "        withExtendedLifetime(bt) { precondition(counter.live == 1 && bt.value.id == 11) }\n"
    "        let nested = Box(value: Box(value: Token(counter, 33)))\n"
    "        withExtendedLifetime(bt) {\n"
    "            withExtendedLifetime(nested) {\n"
    "                precondition(counter.live == 2 && nested.value.value.id == 33)\n"
    "            }\n"
    "        }\n"
    "        precondition(String(reflecting: type(of: bi)) == \"Lab.Box<Swift.Int>\")\n"
    "        precondition(Array(Mirror(reflecting: bi).children).first?.label == \"value\")\n"
    "    }\n"
    "    precondition(counter.live == 0)\n"
    "    if isGen { precondition(getBoxDeinits() == 5) }\n"
    "\n"
    "    do {\n"
    "        let n2 = Node(value: Token(counter, 2), next: Node(value: Token(counter, 3), next: nil))\n"
    "        let n1 = Node(value: Token(counter, 1), next: n2)\n"
    "        withExtendedLifetime(n1) {\n"
    "            precondition(counter.live == 3)\n"
    "            precondition(n1.value.id == 1 && n1.next!.value.id == 2 && n1.next!.next!.value.id == 3)\n"
    "            n1.value = Token(counter, 10)\n"
    "            precondition(counter.live == 3 && n1.value.id == 10)\n"
    "            n2.next = nil\n"
    "            precondition(counter.live == 2)\n"
    "            if isGen { precondition(getNodeDeinits() == 1) }\n"
    "        }\n"
    "        let ns = Node(value: text, next: Node(value: text + \"#\", next: nil))\n"
    "        precondition(ns.value == text && ns.next!.value == text + \"#\")\n"
    "    }\n"
    "    precondition(counter.live == 0)\n"
    "    if isGen { precondition(getNodeDeinits() == 5) }\n"
    "}\n"
    "\n"
    "@inline(never) func testGenericEnums(_ counter: Counter, _ text: String) {\n"
    "    precondition(MemoryLayout<Either<Int, Bool>>.size == 9)\n"
    "    precondition(MemoryLayout<Either<Int, Bool>>.stride == 16)\n"
    "    precondition(MemoryLayout<LoadState<Int>>.size == 17)\n"
    "    precondition(MemoryLayout<LoadState<Int>>.stride == 24)\n"
    "    precondition(MemoryLayout<Maybe<Int>>.size == 9)\n"
    "    precondition(MemoryLayout<Maybe<String>>.size == 16)\n"
    "\n"
    "    do {\n"
    "        let e1: Either<Int, String> = .left(77)\n"
    "        let e2: Either<Int, String> = .right(text)\n"
    "        if case .left(let v) = e1 { precondition(v == 77) } else { preconditionFailure() }\n"
    "        if case .right(let s) = e2 { precondition(s == text) } else { preconditionFailure() }\n"
    "        var e3: Either<Token, String> = .left(Token(counter, 5))\n"
    "        withExtendedLifetime(e3) { precondition(counter.live == 1) }\n"
    "        e3 = .right(text + \"@\")\n"
    "        precondition(counter.live == 0)\n"
    "        if case .right(let s) = e3 { precondition(s == text + \"@\") } else { preconditionFailure() }\n"
    "        e3 = .left(Token(counter, 9))\n"
    "        withExtendedLifetime(e3) { precondition(counter.live == 1) }\n"
    "        let e4 = e3\n"
    "        withExtendedLifetime(e4) { precondition(counter.live == 1) }\n"
    "        if case .left(let t) = e4 { precondition(t.id == 9) } else { preconditionFailure() }\n"
    "        var oe: Either<Token, String>? = e3\n"
    "        precondition(oe != nil)\n"
    "        oe = nil\n"
    "        precondition(oe == nil)\n"
    "    }\n"
    "    precondition(counter.live == 0)\n"
    "\n"
    "    do {\n"
    "        var st: LoadState<Token> = .loading\n"
    "        if case .loading = st {} else { preconditionFailure() }\n"
    "        st = .loaded(Token(counter, 21))\n"
    "        withExtendedLifetime(st) { precondition(counter.live == 1) }\n"
    "        if case .loaded(let t) = st { precondition(t.id == 21) } else { preconditionFailure() }\n"
    "        st = .failed(text + \"!\")\n"
    "        precondition(counter.live == 0)\n"
    "        if case .failed(let msg) = st { precondition(msg == text + \"!\") } else { preconditionFailure() }\n"
    "        st = .loading\n"
    "        if case .loading = st {} else { preconditionFailure() }\n"
    "        st = .loaded(Token(counter, 30))\n"
    "        let stCopy = st\n"
    "        if case .loaded(let t) = stCopy { precondition(t.id == 30) } else { preconditionFailure() }\n"
    "        var ost: LoadState<Token>? = st\n"
    "        precondition(ost != nil)\n"
    "        ost = nil\n"
    "        precondition(ost == nil)\n"
    "        precondition(String(reflecting: type(of: st)) == \"Lab.LoadState<Driver.Token>\")\n"
    "    }\n"
    "    precondition(counter.live == 0)\n"
    "\n"
    "    do {\n"
    "        var m: Maybe<Token> = .empty\n"
    "        if case .empty = m {} else { preconditionFailure() }\n"
    "        m = .value(Token(counter, 44))\n"
    "        if case .value(let t) = m { precondition(t.id == 44) } else { preconditionFailure() }\n"
    "        let nest: Either<LoadState<Token>, String> = .left(.loaded(Token(counter, 88)))\n"
    "        if case .left(.loaded(let t)) = nest { precondition(t.id == 88) } else { preconditionFailure() }\n"
    "    }\n"
    "    precondition(counter.live == 0)\n"
    "}\n"
    "\n"
    "@inline(never) func testMultiConformance(_ counter: Counter, _ text: String) {\n"
    "    precondition(pick(3, 9) == 9)\n"
    "    precondition(pick(9, 3) == 9)\n"
    "    precondition(pick(5, 5) == 5)\n"
    "    precondition(pick(1.5, 2.5) == 2.5)\n"
    "    precondition(pick(\"alpha\", \"zeta\") == \"zeta\")\n"
    "    precondition(pick(text, text + \"z\") == text + \"z\")\n"
    "    let rCounter = Counter()\n"
    "    let r1 = Ranked(score: 4, counter: rCounter)\n"
    "    let r2 = Ranked(score: 7, counter: rCounter)\n"
    "    precondition(pick(r1, r2).score == 7 && rCounter.live == 11)\n"
    "    precondition(pick(r1, r1).score == 4 && rCounter.live == 12)\n"
    "\n"
    "    let mp = metaPtr(SortedSet<Int>.self)\n"
    "    precondition(mp.load(fromByteOffset: 16, as: UnsafeRawPointer.self) == metaPtr(Int.self))\n"
    "    precondition(mp.load(fromByteOffset: 24, as: UInt.self) != 0)\n"
    "    precondition(mp.load(fromByteOffset: 32, as: UInt.self) != 0)\n"
    "    precondition(mp.load(fromByteOffset: 40, as: UInt32.self) == 0)\n"
    "    var ss = SortedSet(items: [3, 1, 2])\n"
    "    ss.items.sort()\n"
    "    precondition(ss.items == [1, 2, 3])\n"
    "    let sss = SortedSet(items: [text, \"a\"])\n"
    "    precondition(sss.items.count == 2 && sss.items[0] == text)\n"
    "    precondition(combine(Dual(base: 10), 4) == (18 + 26))\n"
    "}\n"
    "\n"
    "@inline(never) func testConditionalConformances(_ counter: Counter, _ text: String) {\n"
    "    precondition(genericEq(Box(value: 10), Box(value: 10)))\n"
    "    precondition(!genericEq(Box(value: 10), Box(value: 11)))\n"
    "    precondition(genericEq(Box(value: text), Box(value: text)))\n"
    "    precondition(!genericEq(Box(value: text), Box(value: text + \"!\")))\n"
    "    precondition(genericEq(Box(value: Token(counter, 5)), Box(value: Token(counter, 5))))\n"
    "    precondition(!genericEq(Box(value: Token(counter, 5)), Box(value: Token(counter, 6))))\n"
    "    precondition(counter.live == 0)\n"
    "\n"
    "    precondition(genericEq(Pair(first: 1, second: text), Pair(first: 1, second: text)))\n"
    "    precondition(!genericEq(Pair(first: 1, second: text), Pair(first: 2, second: text)))\n"
    "    precondition(!genericEq(Pair(first: 1, second: text), Pair(first: 1, second: text + \"?\")))\n"
    "    precondition(genericEq(\n"
    "        Pair(first: Box(value: 42), second: Pair(first: text, second: true)),\n"
    "        Pair(first: Box(value: 42), second: Pair(first: text, second: true))))\n"
    "    precondition(!genericEq(\n"
    "        Pair(first: Box(value: 42), second: Pair(first: text, second: true)),\n"
    "        Pair(first: Box(value: 43), second: Pair(first: text, second: true))))\n"
    "    precondition(genericEq(\n"
    "        Wrapped(head: 7, tail: [text, \"b\"]),\n"
    "        Wrapped(head: 7, tail: [text, \"b\"])))\n"
    "    precondition(!genericEq(\n"
    "        Wrapped(head: nil as Int?, tail: [text]),\n"
    "        Wrapped(head: 7, tail: [text])))\n"
    "    precondition(genericEq(\n"
    "        Wrapped(head: nil as Int?, tail: [text]),\n"
    "        Wrapped(head: nil as Int?, tail: [text])))\n"
    "    precondition(!genericEq(\n"
    "        Wrapped(head: 7, tail: [text, \"a\"]),\n"
    "        Wrapped(head: 7, tail: [text, \"b\"])))\n"
    "    let sc = Counter()\n"
    "    let p1 = Ranked(score: 3, counter: sc), p2 = Ranked(score: 4, counter: sc)\n"
    "    precondition(!genericEq(Pair(first: p1, second: p1), Pair(first: p2, second: p1)))\n"
    "    precondition(sc.live == 1) /* short-circuit && */\n"
    "}\n"
    "\n"
    "@main struct Run {\n"
    "    static func main() {\n"
    "        let isGen = CommandLine.arguments.contains(\"--gen\")\n"
    "        let counter = Counter()\n"
    "        for i in 0..<50 {\n"
    "            let text = String(repeating: String(i), count: 55)\n"
    "            testGenericClasses(counter, text, isGen)\n"
    "            precondition(counter.live == 0)\n"
    "            testGenericEnums(counter, text)\n"
    "            precondition(counter.live == 0)\n"
    "            testMultiConformance(counter, text)\n"
    "            precondition(counter.live == 0)\n"
    "            testConditionalConformances(counter, text)\n"
    "            precondition(counter.live == 0)\n"
    "        }\n"
    "        print(\"WAVE25C_OK\")\n"
    "    }\n"
    "}\n";

int main(int argc, char **argv) {
    bool emit_only = argc == 2 && !strcmp(argv[1], "--emit-only");
    CHECK(argc == 1 || emit_only);
    emit_module("Generated.o");
    write_file("counters.c", counters_c);
    write_file("Contracts.swift", contracts_swift);
    write_file("Lab.swift", lab_swift);
    write_file("Driver.swift", driver_swift);
    printf("EMIT_OK\n");
    return 0;
}

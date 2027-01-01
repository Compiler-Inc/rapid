/*
 * test_expected.c: the promises of a small module, made from its declarations. What each file has to define was read
 * from the objects of the stock compiler for the same two files; stock_expected.c does that for whole programs.
 */
#include "gate_expected.h"
#include "check.h"
#include "expand.h"
#include "parser.h"

static const char library[] = "// module: Swift\npublic struct Int {}\npublic protocol Error {}\n"
                              "public typealias AnyObject = Builtin.AnyObject\n"
                              "@_marker public protocol Copyable: ~Escapable {}\n"
                              "@_marker public protocol Escapable: ~Copyable {}\n";
static const char first[] =
    "public func shown(_ x: Int) -> Int { x }\n"
    "func inside(a: Int, b c: Int) {}\n"
    "private func alone() {}\n"
    "public func later(_ x: Int) async -> Int { x }\n"
    "@inline(never) func fails() throws {}\n";
static const char second[] =
    "fileprivate func hidden() {}\n"
    "internal func other(_ f: (Int) -> Int) {}\n";

static const char classes[] =
    "public protocol Empty {}\n"
    "open class Base { public init() {}; init(i: Int) {}; func inner() {}; private func own() {}; final func last() {} }\n"
    "open class Next: Base { public override init() {}; override init(i: Int) {}; override func inner() {} }\n"
    "public class Closed { public init() {}; func inner() {}; private func own() {} }\n"
    "public struct Copied { @_alwaysEmitIntoClient public var x: Int { 1 } }\n"
    "struct Nothing {}\n"
    "let none: Nothing = Nothing()\n"
    "let some: Int = Int()\n";
static const char conditions[] =
    "protocol P { func p() }\n"
    "struct Same<T> {}\n"
    "struct Held<T> {}\n"
    "struct Any1<T> {}\n"
    "extension Same: P where T == Int { func p() {} }\n"
    "extension Any1: P where T: AnyObject { func p() {} }\n"
    "extension Held: P where T: P { func p() {} }\n"
    "protocol Q { associatedtype A }\n"
    "struct Box<T> { typealias A = Self }\n"
    "extension Box: Q where T == Int {}\n"
    "struct Pair<T, U> { typealias A = U }\n"
    "extension Pair: Q where T == Int {}\n"
    "struct Key<T, U> { typealias A = T }\n"
    "extension Key: Q where T == Int {}\n";
/* Other packages make default arguments and initial values for themselves; those of our own call ours. */
static const char packages[] =
    "package struct Near { package init(x: Int = 1) {}; @usableFromInline init(y: Int = 3) {} }\n"
    "public struct Far { public init(x: Int = 1) {}; package init(z: Int = 2) {} }\n"
    "@frozen package struct Fixed { package var s: Int = 5 }\n"
    "@usableFromInline @frozen package struct Copied { package var s: Int = 5 }\n"
    "@usableFromInline package func open(_ x: Int = 1) {}\n";

static const char members[] =
    "public final class Last { init(i: Int) {}; private init(a: Int) {} }\n"
    "public class Table { private init(a: Int) {} }\n"
    "public struct Plain { public static var kept: Int { 1 }; public var one: Unique { 1 }; public var two: Int { 1 } }\n"
    "extension Plain { public static let far: Int = Int(); public static var made: Int { 1 } }\n"
    "public struct Unique: ~Copyable { public var id: Int { 1 }; public static var all: Int { 1 } }\n"
    "public struct Perhaps<T: ~Copyable>: ~Copyable { public var id: Int { 1 } }\n"
    "extension Perhaps: Copyable where T: Copyable {}\n"
    "public final class Holder<T: ~Copyable> {}\n";

static const char generic_fields[] =
    "public struct Empty {}\n"
    "public class Box<T> { public var cb: (T) -> (); public var x: Int }\n"
    "public struct Outer<T> { public class Inner { public var cb: (T) -> (); public var x: Int } }\n"
    "public class PrivOpen<T> { private var t: T; public var x: Int; public var e: Empty }\n"
    "public class PrivFixed<T> { private var cb: (T) -> (); public var x: Int }\n"
    "public class BaseG<U> { public var cb: (U) -> (); public var u: U }\n"
    "public class SubG<T>: BaseG<Int> { public var y: Int }\n"
    "public class SubU<T>: BaseG<T> { public var y: Int; public var e: Empty }\n"
    "public class RefBox<T: AnyObject> { public unowned var item: T; public var x: Int }\n";

typedef struct Want { const char *symbol; IrLinkage linkage; GateKind kind; uint32_t file; } Want;

static OneCx *open_module(const char *const *texts, uint32_t count) {
    OneCx *cx = one_test_cx("M");
    ((OneOptions *)(uintptr_t)cx->options)->parse_as_library = true;
    Arena *arena = cx->module->arena;
    cx->module->files = ONE_NEW_N(arena, OneFile, count);
    cx->module->file_count = count;
    const char *why = NULL;
    CHECK(dcl_add_prelude(cx, library, sizeof(library) - 1u, &why));
    StrView *sources = ONE_NEW_N(arena, StrView, count);
    for (uint32_t i = 0; i < count; i++) sources[i] = sv_make(texts[i], (uint32_t)strlen(texts[i]));
    const OperatorTable *operators = parse_operator_table(arena, sources, count);
    for (uint32_t i = 0; i < count; i++) {
        ParseResult result = {0};
        OneFile *f = &cx->module->files[i];
        f->path = i ? "b.swift" : "a.swift";
        f->source = parse_source_file_with(arena, sources[i].ptr, sources[i].len, operators, &result);
        CHECK(f->source && result.ok);
        one_normal_forms(cx, f->source);
        CHECK(dcl_add_names(cx, f->source, i));
    }
    for (uint32_t i = 0; i < count; i++) CHECK(dcl_add_members(cx, cx->module->files[i].source, i));
    CHECK(dcl_infer_all(cx));
    return cx;
}

static void print_reasons(const OneCx *cx) {
    for (uint32_t i = 0; i < cx->refusals.count; i++)
        fprintf(stderr, "    %s %s\n", cx->refusals.items[i].text, cx->refusals.items[i].symbol ? cx->refusals.items[i].symbol : "");
}

/* A question that another package has still to answer: the promises cannot be compared before that. */
static bool waits(const OneCx *cx) {
    for (uint32_t i = 0; i < cx->refusals.count; i++)
        if (strstr(cx->refusals.items[i].text, "is not written yet")) {
            fprintf(stderr, "NOT RUN: the promises of two files: %s\n", cx->refusals.items[i].text);
            return true;
        }
    return false;
}

/* NULL: something about a file is not known. */
static const GateIndex *index_of(OneCx *cx) {
    const GateIndex *g = gate_index(cx);
    for (cx->file = 0; g && cx->file < cx->module->file_count; cx->file++) {
        const GateSymbol *list;
        uint32_t count;
        if (!gate_expected(cx, &list, &count)) g = NULL;
    }
    cx->file = 0;
    return g;
}

static void two_files(void) {
    static const Want wants[] = {
        {"$s1M5shownyS2iF", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M6inside1a1bySi_SitF", IR_HIDDEN, GATE_FUNCTION, 0},
        {"$s1M5lateryS2iYaF", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M5lateryS2iYaFTu", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M5failsyyKF", IR_HIDDEN, GATE_FUNCTION, 0},
        {"$s1M5otheryyS2iXEF", IR_HIDDEN, GATE_FUNCTION, 1},
    };
    const char *texts[] = {first, second};
    OneCx *cx = open_module(texts, 2);
    const GateIndex *g = index_of(cx);
    if (waits(cx)) {
        CHECK(!g);
        one_test_cx_free(cx);
        return;
    }
    if (!CHECK(g != NULL)) print_reasons(cx);
    uint32_t promised = 0;
    for (uint32_t file = 0; g && file < 2; file++) {
        uint32_t count = 0;
        (void)gate_of_file(g, file, &count);
        promised += count;
    }
    CHECK(promised == sizeof(wants) / sizeof(*wants));
    for (size_t i = 0; g && i < sizeof(wants) / sizeof(*wants); i++) {
        const GateSymbol *s = gate_find(g, wants[i].symbol);
        if (!CHECK(s && s->linkage == wants[i].linkage && s->kind == wants[i].kind && s->file == wants[i].file))
            fprintf(stderr, "    %s: %s\n", wants[i].symbol, s ? s->what : "not promised");
    }
    CHECK(!g || !gate_find(g, "$s1M5aloneyyF"));
    one_test_cx_free(cx);
}

/* Measured on stock objects: who sees the functions of an open class, and which records are not there at all. */
static void one_file(const char *text, const Want *wants, size_t count, const char *const *never, size_t never_count) {
    OneCx *cx = open_module(&text, 1);
    const GateIndex *g = index_of(cx);
    if (waits(cx)) {
        CHECK(!g);
        one_test_cx_free(cx);
        return;
    }
    if (!CHECK(g != NULL)) print_reasons(cx);
    for (size_t i = 0; g && i < count; i++) {
        const GateSymbol *s = gate_find(g, wants[i].symbol);
        if (!CHECK(s && s->linkage == wants[i].linkage && s->kind == wants[i].kind))
            fprintf(stderr, "    %s: %s\n", wants[i].symbol, s ? s->what : "not promised");
    }
    for (size_t i = 0; g && i < never_count; i++)
        if (!CHECK(!gate_find(g, never[i]))) fprintf(stderr, "    %s is promised\n", never[i]);
    one_test_cx_free(cx);
}

static void special_cases(void) {
    static const Want of_classes[] = {
        {"$s1M4BaseC5inneryyF", IR_PUBLIC, GATE_FUNCTION, 0}, {"$s1M4BaseC5inneryyFTq", IR_HIDDEN, GATE_RECORD, 0},
        {"$s1M4BaseC4lastyyF", IR_HIDDEN, GATE_FUNCTION, 0}, {"$s1M4BaseC1iACSi_tcfC", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M4BaseC1iACSi_tcfc", IR_HIDDEN, GATE_FUNCTION, 0}, {"$s1M4NextC5inneryyF", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M6ClosedC5inneryyF", IR_HIDDEN, GATE_FUNCTION, 0}, {"$s1M5EmptyMp", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M6CopiedV1xSivg", IR_PUBLIC_NON_ABI, GATE_FUNCTION, 0}, {"$s1M6CopiedV1xSivpMV", IR_PUBLIC, GATE_RECORD, 0},
    };
    static const char *const not_there[] = {"$s1M5EmptyTL", "$s1M4noneAA7NothingVvp", "$s1M4NextC5inneryyFTq"};
    static const Want of_conditions[] = {
        {"$s1M4SameVyxGAA1PAASiRszlWP", IR_HIDDEN, GATE_RECORD, 0}, {"$s1M4Any1VyxGAA1PAARlzClWP", IR_HIDDEN, GATE_RECORD, 0},
        {"$s1M4HeldVyxGAA1PA2aERzlMc", IR_HIDDEN, GATE_RECORD, 0},
        {"$s1M3BoxVyxGAA1QAASiRszlWP", IR_HIDDEN, GATE_RECORD, 0},
        {"$s1M3KeyVyxq_GAA1QAASiRszrlWP", IR_HIDDEN, GATE_RECORD, 0},
    };
    static const char *const not_fixed[] = {"$s1M4HeldVyxGAA1PA2aERzlWP", "$s1M4PairVyxq_GAA1QAASiRszrlWP"};
    static const Want of_members[] = {
        {"$s1M5TableC1aACSi_tc33_2A7498D4606CCC8B86CCF92D28534D8FLlfC", IR_HIDDEN, GATE_FUNCTION, 0},
        {"$s1M5PlainV4keptSivpZMV", IR_PUBLIC, GATE_RECORD, 0}, {"$s1M5PlainV4madeSivpZMV", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M5PlainV3twoSivpMV", IR_PUBLIC, GATE_RECORD, 0}, {"$s1M6UniqueV3allSivpZMV", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M7PerhapsVAARi_zrlE2idSivpMV", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M6HolderCAARi_zrlEfD", IR_PUBLIC, GATE_FUNCTION, 0}, {"$s1M6HolderCAARi_zrlEfd", IR_PUBLIC, GATE_FUNCTION, 0},
    };
    static const char *const no_members[] = {
        "$s1M4LastC1aACSi_tc33_2A7498D4606CCC8B86CCF92D28534D8FLlfC", "$s1M5PlainV3farSivpZMV", "$s1M5PlainV3oneAA6UniqueVvpMV",
        "$s1M6UniqueV2idSivpMV",
    };
    static const Want of_packages[] = {
        {"$s1M4NearV1xACSi_tcfcfA_", IR_PUBLIC, GATE_FUNCTION, 0}, {"$s1M4NearV1yACSi_tcfcfA_", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M3FarV1xACSi_tcfcfA_", IR_PUBLIC_NON_ABI, GATE_FUNCTION, 0},
        {"$s1M3FarV1zACSi_tcfcfA_", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M5FixedV1sACSi_tcfcfA_", IR_HIDDEN, GATE_FUNCTION, 0}, {"$s1M5FixedV1sSivpfi", IR_PUBLIC, GATE_FUNCTION, 0},
        {"$s1M6CopiedV1sSivpfi", IR_PUBLIC_NON_ABI, GATE_FUNCTION, 0},
        {"$s1M4openyySiFfA_", IR_PUBLIC_NON_ABI, GATE_FUNCTION, 0},
    };
    static const Want of_generic_fields[] = {
        {"$s1M3BoxC2cbyyxcvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M3BoxC1xSivpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M5OuterV5InnerC2cbyyxcvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M5OuterV5InnerC1xSivpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M8PrivOpenC1eAA5EmptyVvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M9PrivFixedC1xSivpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M5BaseGC2cbyyxcvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M4SubGC1ySivpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M4SubUC1eAA5EmptyVvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M6RefBoxC4itemxvpWvd", IR_PUBLIC, GATE_RECORD, 0},
        {"$s1M6RefBoxC1xSivpWvd", IR_PUBLIC, GATE_RECORD, 0},
    };
    static const char *const no_generic_fields[] = {
        "$s1M8PrivOpenC1xSivpWvd",
        "$s1M5BaseGC1uxvpWvd",
        "$s1M4SubUC1ySivpWvd",
    };
    one_file(generic_fields, of_generic_fields, sizeof(of_generic_fields) / sizeof(*of_generic_fields), no_generic_fields,
             sizeof(no_generic_fields) / sizeof(*no_generic_fields));
    one_file(packages, of_packages, sizeof(of_packages) / sizeof(*of_packages), NULL, 0);
    one_file(members, of_members, sizeof(of_members) / sizeof(*of_members), no_members, 4);
    one_file(classes, of_classes, sizeof(of_classes) / sizeof(*of_classes), not_there, 3);
    one_file(conditions, of_conditions, sizeof(of_conditions) / sizeof(*of_conditions), not_fixed, sizeof(not_fixed) / sizeof(*not_fixed));
}

/* Whose symbols are not known is never let through: the file is refused, with a reason. */
static void not_measured(void) {
    static const char *const texts[] = {
        "@backDeployed(before: iOS 18) public func f() {}\n",
        "public func f(_ x: Missing) {}\n",
    };
    for (size_t i = 0; i < sizeof(texts) / sizeof(*texts); i++) {
        OneCx *cx = open_module(&texts[i], 1);
        cx->refusals.count = 0;
        CHECK(!index_of(cx) && cx->refusals.count > 0);
        one_test_cx_free(cx);
    }
    const char *mixed[] = {texts[1], "func f() {}\n"};
    OneCx *two = open_module(mixed, 2);
    two->refusals.count = 0;
    const GateIndex *g = gate_index(two);
    CHECK(g && !two->refusals.count && !gate_knows_all(g) && gate_knows_file(two, g, 1) && !two->refusals.count);
    CHECK(g && !gate_knows_file(two, g, 0) && two->refusals.count > 0);
    one_test_cx_free(two);
}

static void evolving(void) {
    const char *text = "public func f() {}\npublic enum Flag { case off, on(Int) }\n";
    OneCx *cx = open_module(&text, 1);
    ((OneOptions *)(uintptr_t)cx->options)->evolution = true;
    const GateIndex *g = index_of(cx);
    if (cx->refusals.count) print_reasons(cx);
    if (CHECK(g && gate_knows_all(g) && !cx->refusals.count)) {
        const GateSymbol *entry = gate_find(g, "$s1M1fyyF");
        CHECK(entry && entry->kind == GATE_FUNCTION && entry->linkage == IR_PUBLIC);
        const GateSymbol *tag = gate_find(g, "$s1M4FlagO3offyA2CmFWC");
        CHECK(tag && tag->kind == GATE_RECORD && tag->linkage == IR_PUBLIC);
        CHECK(!gate_find(g, "$s1M4FlagO5otheryA2CmFWC"));
    }
    one_test_cx_free(cx);
}

int main(void) {
    two_files();
    special_cases();
    not_measured();
    evolving();
    return check_done("expected symbols");
}

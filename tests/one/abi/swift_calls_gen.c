/* Random Swift types and signatures. Two programs result: Sizes.swift asks
 * the compiler for every layout, then Calls.swift and Plans.c run each
 * signature in both directions with the locations of abi_call.
 *   swift_calls_gen SEED COUNT sizes
 *   swift_calls_gen SEED COUNT calls < output of the first program
 * Calls.swift is compiled with -parse-as-library, -Onone or -O, and linked
 * with Plans.c and swift_calls_rt.c. For -Onone say calls-Onone. With -O
 * -Xfrontend -enable-copy-propagation=false avoids a compiler crash. The
 * program prints FAIL for every value that arrives changed. */
#include "fixture.c"
#include "swift_calls.h"

typedef enum { N_LEAF, N_STRUCT, N_TUPLE, N_ENUM, N_OPTIONAL } Kind;
typedef struct Node Node;
struct Node {
    Kind kind;
    char name[160];
    const char *make, *equal;       /* leaves: expression of r, comparison of a and b */
    const Ty *ty;
    uint32_t id, size, align, count, depth, cases, weight, extent;
    bool memory, function;
    Node *parts[8];
};
typedef enum { F_FREE, F_METHOD, F_MUTATING, F_CLASS, F_STATIC, F_CLASS_STATIC, F_CLOSURE } Form;
typedef struct { Node *n; bool by_reference, generic; } Param;
typedef struct {
    Form form;
    bool async;
    unsigned throws;                /* 0, 1 any, 2 typed, 3 generic */
    Param params[16];
    uint32_t count;                 /* self included, last */
    Node *result;
    int generic;                    /* parameter with type T, or -1 */
    uint32_t generic_results;       /* mask of tuple elements of type T */
    Node *error;
} Func;

static uint64_t seed;
static uint32_t roll(uint32_t limit) {
    uint64_t z = seed += UINT64_C(0x9e3779b97f4a7c15);
    z = (z ^ (z >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    z = (z ^ (z >> 27)) * UINT64_C(0x94d049bb133111eb);
    return (uint32_t)((z ^ (z >> 31)) % limit);
}

static OneCx cx;
static ONE_VEC(Node *) nodes;
static Node *object, *class_meta, *thin_meta;
static uint32_t leaves;

static const Ty *raw(const char *name, uint32_t size, uint32_t align) {
    return fx_type(&cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(name)}, fx_fixed(size, align));
}

static const Ty *wrap(const Ty *const *fields, const uint32_t *offsets, uint32_t n, uint32_t size, uint32_t align) {
    return fx_record(&cx, fx_decl(&cx, DCL_STRUCT, "Leaf", 0, NULL), NULL, 0, fields, offsets, n, size, align);
}

static Node *node(Kind kind, const char *name, uint32_t size, uint32_t align) {
    Node *n = ONE_NEW(cx.arena, Node);
    *n = (Node){.kind = kind, .id = nodes.count, .size = size, .align = align, .weight = 1, .extent = size};
    CHECK(snprintf(n->name, sizeof(n->name), "%s", name) < (int)sizeof(n->name));
    *ONE_PUSH(cx.arena, &nodes) = n;
    return n;
}

static Node *leaf_node(const char *name, const Ty *ty, uint32_t size, uint32_t align, const char *make) {
    Node *n = node(N_LEAF, name, size, align);
    n->ty = ty;
    n->make = make;
    n->equal = "a == b";
    return n;
}

static Node *number(const char *name, const char *builtin, uint32_t size, uint32_t weight, const char *make) {
    uint32_t align = size < 16 ? size : 16;
    const Ty *field = raw(builtin, size, align);
    Node *n = leaf_node(name, wrap(&field, &(uint32_t){0}, 1, size, align), size, align, make);
    n->weight = weight;
    return n;
}

static const Ty *reference(Ty t) {
    TlInfo i = fx_fixed(8, 8);
    i.is.trivial = false;
    i.is.single_ref = true;
    return fx_type(&cx, t, i);
}

static void make_leaves(void) {
    static char texts[64][64];
    uint32_t used = 0;
    number("Bool", "Int1", 1, 4, "r.n() & 1 == 0");
    static const uint32_t widths[] = {8, 16, 32, 64};
    for (uint32_t i = 0; i < 8; ++i) {
        char *name = texts[used++], *builtin = texts[used++], *make = texts[used++];
        snprintf(name, 64, "%sInt%u", i & 1 ? "U" : "", widths[i / 2]);
        snprintf(builtin, 64, "Int%u", widths[i / 2]);
        snprintf(make, 64, "%s(truncatingIfNeeded: r.n())", name);
        number(name, builtin, widths[i / 2] / 8, 3, make);
    }
    number("UInt128", "Int128", 16, 4, "UInt128(r.n()) << 64 | UInt128(r.n())");
    number("Int128", "Int128", 16, 1, "Int128(truncatingIfNeeded: r.n()) << 63 | 5");
    number("Float16", "FPIEEE16", 2, 3, "Float16(r.n() & 1023) + 0.5");
    number("Float", "FPIEEE32", 4, 6, "Float(r.n() & 65535) + 0.25");
    number("Double", "FPIEEE64", 8, 6, "Double(r.n() & 0xffffffff) + 0.125");
    static const struct { const char *name, *item; uint32_t size, lanes, storage; } vectors[] = {
        {"SIMD2<UInt8>", "Int8", 1, 2, 2}, {"SIMD4<Int8>", "Int8", 1, 4, 4}, {"SIMD8<UInt8>", "Int8", 1, 8, 8},
        {"SIMD2<Int16>", "Int16", 2, 2, 2}, {"SIMD4<UInt16>", "Int16", 2, 4, 4}, {"SIMD2<Float16>", "FPIEEE16", 2, 2, 2},
        {"SIMD4<Float16>", "FPIEEE16", 2, 4, 4}, {"SIMD3<Float16>", "FPIEEE16", 2, 3, 4}, {"SIMD2<Float>", "FPIEEE32", 4, 2, 2},
        {"SIMD3<Float>", "FPIEEE32", 4, 3, 4}, {"SIMD4<Float>", "FPIEEE32", 4, 4, 4}, {"SIMD8<Float>", "FPIEEE32", 4, 8, 8},
        {"SIMD2<Double>", "FPIEEE64", 8, 2, 2}, {"SIMD3<Double>", "FPIEEE64", 8, 3, 4}, {"SIMD8<Double>", "FPIEEE64", 8, 8, 8},
        {"SIMD3<UInt8>", "Int8", 1, 3, 4}, {"SIMD16<Int8>", "Int8", 1, 16, 16}, {"SIMD2<Int64>", "Int64", 8, 2, 2},
        {"SIMD2<Int32>", "Int32", 4, 2, 2}, {"SIMD16<Float>", "FPIEEE32", 4, 16, 16}
    };
    for (uint32_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        char *builtin = texts[used++], *make = texts[used++];
        snprintf(builtin, 64, "Vec%ux%s", vectors[i].storage, vectors[i].item);
        snprintf(make, 64, "%s(repeating: .init(r.n() & 63))", vectors[i].name);
        number(vectors[i].name, builtin, vectors[i].storage * vectors[i].size, 1, make);
    }
    CHECK(used <= 64);

    Dcl *c = fx_decl(&cx, DCL_CLASS, "C", 0, NULL);
    const Ty *ct = reference(nominal(&cx, c, NULL, 0));
    object = leaf_node("C", ct, 8, 8, "objects[Int(r.n() & 3)]");
    object->equal = "a === b";
    object->weight = 3;
    const Ty *pointer = raw("RawPointer", 8, 8);
    leaf_node("UnsafeRawPointer", wrap(&pointer, &(uint32_t){0}, 1, 8, 8), 8, 8,
              "UnsafeRawPointer(bitPattern: UInt(r.n() | 1))!");
    const Ty *text[] = {raw("Int64", 8, 8), reference((Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr("BridgeObject")})};
    leaf_node("String", wrap(text, (uint32_t[]){0, 8}, 2, 16, 8), 16, 8,
              "r.n() & 1 == 0 ? \"small\" : \"a literal that is too long to be stored inline\"")->weight = 2;
    leaf_node("AnyObject", reference((Ty){.kind = TY_EXIST, .as.exist = {.any_object = true}}), 8, 8,
              "objects[Int(r.n() & 3)]")->equal = "a === b";
    leaf_node("any PC", fx_type(&cx, (Ty){.kind = TY_EXIST, .as.exist = {.any_object = true}}, fx_fixed(16, 8)),
              16, 8, "objects[Int(r.n() & 3)]")->equal = "a === b";
    class_meta = leaf_node("C.Type", fx_meta(&cx, ct, TY_META_THICK), 8, 8, "r.n() & 1 == 0 ? C.self : D.self");
    leaf_node("any P.Type", fx_type(&cx, (Ty){.kind = TY_EXIST_META, .meta = TY_META_THICK, .as.inner = ct}, fx_fixed(16, 8)), 16, 8,
              "r.n() & 1 == 0 ? C.self : Q.self");
    const Ty *lf = fx_type(&cx, (Ty){.kind = TY_LFUNC, .as.lfunc = fx_sig(&cx, &(IrSig){.rep = IR_REP_THICK})}, fx_fixed(16, 8));
    Node *f = leaf_node("Fn", lf, 16, 8, "closures[Int(r.n() & 3)].f");
    f->equal = "same(BoxFn(f: a), BoxFn(f: b))";
    f->function = true;
    lf = fx_type(&cx, (Ty){.kind = TY_LFUNC, .as.lfunc = fx_sig(&cx, &(IrSig){.rep = IR_REP_C})}, fx_fixed(8, 8));
    f = leaf_node("CFn", lf, 8, 8, "r.n() & 1 == 0 ? cfn1 : cfn2");
    f->equal = "unsafeBitCast(a, to: Int.self) == unsafeBitCast(b, to: Int.self)";
    f->function = true;
    TlInfo opaque = fx_fixed(32, 8);
    opaque.is.address_only = true;
    Node *any = leaf_node("Any", fx_type(&cx, (Ty){.kind = TY_EXIST}, opaque), 32, 8, "Int(truncatingIfNeeded: r.n())");
    any->equal = "(a as! Int) == (b as! Int)";
    any->memory = true;
    const Ty *owner = fx_type(&cx, (Ty){.kind = TY_REF, .as.ref = {.kind = TY_REF_UNOWNED, .type = ct}}, fx_fixed(8, 8));
    leaf_node("Un", wrap(&owner, &(uint32_t){0}, 1, 8, 8), 8, 8, "Un(c: objects[Int(r.n() & 3)])")->equal = "a.c === b.c";
    owner = fx_type(&cx, (Ty){.kind = TY_REF, .as.ref = {.kind = TY_REF_UNOWNED, .type = object->ty}}, fx_fixed(16, 8));
    leaf_node("UnP", wrap(&owner, &(uint32_t){0}, 1, 16, 8), 16, 8, "UnP(c: objects[Int(r.n() & 3)])")->equal = "a.c === b.c";
    owner = fx_type(&cx, (Ty){.kind = TY_REF, .as.ref = {.kind = TY_REF_UNMANAGED, .type = object->ty}}, fx_fixed(16, 8));
    leaf_node("UnQ", wrap(&owner, &(uint32_t){0}, 1, 16, 8), 16, 8, "UnQ(c: objects[Int(r.n() & 3)])")->equal = "a.c === b.c";
    /* An unowned reference that may be to an Objective-C object stays in memory. */
    owner = fx_type(&cx, (Ty){.kind = TY_REF, .as.ref = {.kind = TY_REF_UNOWNED, .type = object->ty}}, opaque);
    ((FieldLayout *)owner)->info.size = 16;
    any = leaf_node("UnO", wrap(&owner, &(uint32_t){0}, 1, 16, 8), 16, 8, "UnO(c: objects[Int(r.n() & 3)])");
    any->equal = "a.c === b.c";
    any->memory = true;
    ((FieldLayout *)any->ty)->info.is.address_only = true;
    owner = fx_type(&cx, (Ty){.kind = TY_REF, .as.ref = {.kind = TY_REF_UNMANAGED, .type = ct}}, fx_fixed(8, 8));
    leaf_node("Unmanaged<C>", wrap(&owner, &(uint32_t){0}, 1, 8, 8), 8, 8,
              "Unmanaged.passUnretained(objects[Int(r.n() & 3)])")->equal = "a.toOpaque() == b.toOpaque()";
    const Ty *executor = raw("Executor", 16, 8);
    leaf_node("UnownedSerialExecutor", wrap(&executor, &(uint32_t){0}, 1, 16, 8), 16, 8,
              "unsafeBitCast((objects[Int(r.n() & 3)], 0), to: UnownedSerialExecutor.self)")->equal =
        "same(a, b)";
    const Ty *job = raw("RawUnsafeContinuation", 8, 8);
    leaf_node("UnsafeContinuation<Int, Never>", wrap(&job, &(uint32_t){0}, 1, 8, 8), 8, 8,
              "unsafeBitCast(objects[Int(r.n() & 3)], to: UnsafeContinuation<Int, Never>.self)")->equal =
        "unsafeBitCast(a, to: Int.self) == unsafeBitCast(b, to: Int.self)";
    job = raw("Job", 8, 8);
    leaf_node("UnownedJob", wrap(&job, &(uint32_t){0}, 1, 8, 8), 8, 8, "unsafeBitCast(objects[Int(r.n() & 3)], to: UnownedJob.self)")->equal =
        "unsafeBitCast(a, to: Int.self) == unsafeBitCast(b, to: Int.self)";
    thin_meta = leaf_node("Int.Type", fx_meta(&cx, ty_builtin(&cx, "Int64"), TY_META_THIN), 0, 1, "Int.self");
    leaves = nodes.count;
}

static Node *pick(uint32_t limit, uint32_t depth) {
    for (;;) {
        Node *n = nodes.items[roll(4) ? roll(limit) : roll(16)];
        if (n->depth < depth && (n->weight > 1 || !roll(n->kind == N_LEAF ? 3 : 2))) return n;
    }
}

static void add_part(Node *n, Node *part) {
    n->parts[n->count++] = part;
    n->extent += part->extent;
    n->memory |= part->memory;
    n->function |= part->function;
    if (part->depth >= n->depth) n->depth = part->depth + 1;
}

static void compose(void) {
    uint32_t before = nodes.count, kind = roll(10);
    char name[160];
    if (kind < 5) {
        snprintf(name, sizeof(name), "S%u", before);
        Node *n = node(N_STRUCT, name, 0, 1);
        n->depth = 1;
        for (uint32_t i = roll(16) ? 1 + roll(5) : 0; i--;) add_part(n, pick(before, 3));
        n->function = false;
    } else if (kind < 6) {
        Node *n = node(N_TUPLE, "", 0, 1);
        char *p = n->name;
        *p++ = '(';
        for (uint32_t i = 2 + roll(2); i--;) {
            Node *part = pick(before, 3);
            for (unsigned tries = 0; part == thin_meta || strlen(part->name) > 45;) {
                part = pick(before, 3);
                CHECK(++tries < 1000);
            }
            add_part(n, part);
            p += snprintf(p, 60, "%s%s", part->name, i ? ", " : ")");
        }
    } else if (kind < 8) {
        Node *part = pick(before, 3);
        while (part == thin_meta || strlen(part->name) > 145) part = pick(before, 3);
        snprintf(name, sizeof(name), strncmp(part->name, "any", 3) && strcmp(part->name, "Any") &&
                 part != class_meta ? "%s?" : "(%s)?", part->name);
        add_part(node(N_OPTIONAL, name, 0, 1), part);
        nodes.items[before]->cases = 2;
    } else {
        snprintf(name, sizeof(name), "E%u", before);
        Node *n = node(N_ENUM, name, 0, 1);
        n->depth = 1;
        n->cases = 1 + roll(6);
        if (!roll(12)) n->cases = 257 + roll(3);
        uint32_t payloads = roll(5) ? roll(n->cases + 1) : 0;
        if (payloads > 4) payloads = 4;
        for (uint32_t i = 0; i < payloads; ++i) {
            Node *part = pick(before, 3);
            while (part == thin_meta) part = pick(before, 3);
            add_part(n, part);
        }
        n->function = false;
    }
}

static void lower(Node *n) {
    if (n->kind == N_LEAF) return;
    const Ty *types[8];
    uint32_t offsets[8], end = 0;
    if (n->kind == N_ENUM || n->kind == N_OPTIONAL) {
        n->ty = fx_enum(&cx, NULL, n->cases, n->size, n->align);
        TlEnum *e = (TlEnum *)((FieldLayout *)n->ty)->cases;
        for (uint32_t i = 0; i < n->count; ++i) {
            ((TlCase *)e->cases)[i].payload = n->parts[i]->ty;
            if (n->parts[i]->size > e->payload_size) e->payload_size = n->parts[i]->size;
        }
    } else {
        for (uint32_t i = 0; i < n->count; ++i) {
            types[i] = n->parts[i]->ty;
            offsets[i] = (end + n->parts[i]->align - 1) & ~(n->parts[i]->align - 1);
            end = offsets[i] + n->parts[i]->size;
        }
        CHECK(end == n->size);
        n->ty = wrap(types, offsets, n->count, n->size, n->align);
        if (n->kind == N_TUPLE) {
            Ty *t = (Ty *)n->ty;
            TyElem *elems = ONE_NEW_N(cx.arena, TyElem, n->count);
            for (uint32_t i = 0; i < n->count; ++i) elems[i].type = types[i];
            t->kind = TY_TUPLE;
            memset(&t->as, 0, sizeof(t->as));
            t->as.tuple.elems = elems;
            t->as.tuple.count = n->count;
        }
    }
    ((FieldLayout *)n->ty)->info.is.address_only = n->memory;
}

static void declarations(FILE *f) {
    fputs("protocol P {}\nprotocol PC: AnyObject {}\nstruct Q: P {}\nstruct EE: Error { var a: Int; var b: String }\n"
          "class C: P, PC {}\nfinal class D: C {}\ntypealias Fn = () -> Void\ntypealias CFn = @convention(c) () -> Void\n"
          "struct Un { unowned let c: C }\nstruct UnP { unowned let c: C & P }\nstruct UnO { unowned let c: any PC }\nstruct UnQ { unowned(unsafe) let c: any PC }\nstruct BoxFn { var f: Fn }\n"
          "struct R { var s: UInt64\n    mutating func n() -> UInt64 { s = s &* 6364136223846793005 &+ 1442695040888963407; "
          "var z = s; z ^= z >> 31; z = z &* 0x94d049bb133111eb; return z ^ (z >> 29) } }\n"
          "nonisolated(unsafe) let objects: [C] = (0..<4).map { _ in let o = C(); for _ in 0..<100000 { _ = Unmanaged.passRetained(o) }; return o }\n"
          "nonisolated(unsafe) let closures: [BoxFn] = (0..<4).map { i in let o = objects[i]; let b = BoxFn(f: { [o] in _ = o; none(i) })\n"
          "    let w = unsafeBitCast(b, to: (UInt, Unmanaged<AnyObject>).self); for _ in 0..<100000 { _ = w.1.retain() }; return b }\n"
          "@inline(never) func none(_ i: Int) {}\nfunc cf1() {}\nfunc cf2() { none(2) }\n"
          "nonisolated(unsafe) let cfn1: CFn = { cf1() }\nnonisolated(unsafe) let cfn2: CFn = { cf2() }\n"
          "func same<T>(_ a: T, _ b: T) -> Bool { withUnsafeBytes(of: a) { x in withUnsafeBytes(of: b) { y in x.elementsEqual(y) } } }\n", f);
    for (uint32_t i = 0; i < nodes.count; ++i) {
        Node *n = nodes.items[i];
        if (n->kind == N_STRUCT) {
            fprintf(f, "struct S%u: Error {", i);
            for (uint32_t j = 0; j < n->count; ++j) fprintf(f, "%s var f%u: %s", j ? ";" : "", j, n->parts[j]->name);
            fputs(" }\n", f);
        } else if (n->kind == N_ENUM) {
            fprintf(f, "enum E%u: Error {", i);
            for (uint32_t j = 0; j < n->cases; ++j) {
                fprintf(f, "%s case c%u", j ? ";" : "", j);
                if (j < n->count) fprintf(f, "(%s)", n->parts[j]->name);
            }
            fputs(" }\n", f);
        }
        fprintf(f, "struct Bx%u { var v: %s }\n", i, n->name);
    }
}

static void values(FILE *f) {
    for (uint32_t i = 0; i < nodes.count; ++i) {
        Node *n = nodes.items[i];
        fprintf(f, "func mk%u(_ r: inout R) -> %s {\n", i, n->name);
        switch (n->kind) {
        case N_LEAF: fprintf(f, "    return %s\n", n->make); break;
        case N_STRUCT: case N_TUPLE:
            fprintf(f, "    return %s(", n->kind == N_STRUCT ? n->name : "");
            for (uint32_t j = 0; j < n->count; ++j) {
                if (j) fputs(", ", f);
                if (n->kind == N_STRUCT) fprintf(f, "f%u: ", j);
                fprintf(f, "mk%u(&r)", n->parts[j]->id);
            }
            fputs(")\n", f);
            break;
        case N_OPTIONAL:
            fprintf(f, "    if r.n() & 3 == 0 { return nil }\n    return .some(mk%u(&r))\n", n->parts[0]->id);
            break;
        case N_ENUM:
            fprintf(f, "    switch r.n() >> 8 %% %u {\n", n->cases);
            for (uint32_t j = 0; j < n->cases; ++j) {
                if (j + 1 < n->cases) fprintf(f, "    case %u: return .c%u", j, j);
                else fprintf(f, "    default: return .c%u", j);
                if (j < n->count) fprintf(f, "(mk%u(&r))", n->parts[j]->id);
                fputc('\n', f);
            }
            fputs("    }\n", f);
        }
        const char *escaping = n->function && n->kind == N_LEAF ? "@escaping " : "";
        fprintf(f, "}\nfunc eq%u(_ a: %s%s, _ b: %s%s) -> Bool {\n", i, escaping, n->name, escaping, n->name);
        switch (n->kind) {
        case N_LEAF: fprintf(f, "    return %s\n", n->equal); break;
        case N_STRUCT: case N_TUPLE:
            fputs("    return true", f);
            for (uint32_t j = 0; j < n->count; ++j) {
                const char *field = n->kind == N_STRUCT ? "f" : "";
                fprintf(f, "\n        && eq%u(a.%s%u, b.%s%u)", n->parts[j]->id, field, j, field, j);
            }
            fputc('\n', f);
            break;
        case N_OPTIONAL:
            fprintf(f, "    if let x = a, let y = b { return eq%u(x, y) }\n    return a == nil && b == nil\n", n->parts[0]->id);
            break;
        case N_ENUM:
            fputs("    switch (a, b) {\n", f);
            for (uint32_t j = 0; j < n->cases; ++j) {
                if (j < n->count) fprintf(f, "    case (.c%u(let x), .c%u(let y)): return eq%u(x, y)\n", j, j, n->parts[j]->id);
                else fprintf(f, "    case (.c%u, .c%u): return true\n", j, j);
            }
            if (n->cases > 1) fputs("    default: return false\n", f);
            fputs("    }\n", f);
        }
        fputs("}\n", f);
    }
}

/* ---- Signatures ---- */

static Node *value(void) {
    for (;;) {
        Node *n = roll(3) ? nodes.items[leaves + roll(nodes.count - leaves)] : pick(nodes.count, 9);
        if (n->extent <= 160) return n;
    }
}

static Node *named(bool aggregate) {
    for (;;) {
        Node *n = value();
        if (n->kind == N_STRUCT || (!aggregate && n->kind == N_ENUM)) return n;
    }
}

static Func function(void) {
    Func f = {.generic = -1, .form = (Form)roll(F_CLOSURE + 1), .async = !roll(3)};
    if (!roll(3)) f.form = F_FREE;
    uint32_t n = roll(4) ? roll(7) : roll(14);
    for (uint32_t i = 0; i < n; ++i) f.params[f.count++] = (Param){.n = value(), .by_reference = !roll(12)};
    uint32_t error = roll(6);
    f.throws = error < 2 ? 0 : error < 3 ? 1 : 2;
    if (f.throws == 2) f.error = named(false);
    if (roll(8)) f.result = roll(12) ? value() : thin_meta;
    if (f.form == F_FREE && n && !roll(2)) {
        uint32_t i = roll(n);
        if (!f.params[i].n->function && f.params[i].n != thin_meta) {
            f.generic = (int)i;
            f.params[i].generic = true;
            f.params[i].by_reference = false;
            if (f.result && f.result->kind == N_TUPLE)
                for (uint32_t j = 0; j < f.result->count; ++j)
                    if (f.result->parts[j] == f.params[i].n) f.generic_results |= 1u << j;
            if (roll(3)) {
                f.generic_results = 0;
                /* A tuple with T in it, made for this signature. */
                Node *parts[3];
                uint32_t count = 2 + roll(2), at = roll(count), length = 0;
                for (uint32_t j = 0; j < count; ++j) {
                    Node *part = j == at || !roll(4) ? f.params[i].n : value();
                    while (part == thin_meta || strlen(part->name) > 45) part = part == f.params[i].n ? object : value();
                    if (part == f.params[i].n) f.generic_results |= 1u << j;
                    parts[j] = part;
                }
                Node *t = node(N_TUPLE, "", 0, 1);
                for (uint32_t j = 0; j < count; ++j) {
                    add_part(t, parts[j]);
                    length += (uint32_t)snprintf(t->name + length, 60, "%s%s%s", j ? ", " : "(", parts[j]->name, j + 1 < count ? "" : ")");
                }
                f.result = t;
            } else if (roll(2)) {
                f.result = f.params[i].n;
                f.generic_results = 1;
            }
        }
        if (f.throws == 2 && !roll(3)) f.throws = 3;
    }
    if (f.result && f.result->kind != N_TUPLE && f.generic_results &&
        (f.generic < 0 || f.result != f.params[f.generic].n)) f.generic_results = 0;
    Param self = {0};
    switch (f.form) {
    case F_METHOD: self.n = named(false); break;
    case F_MUTATING: self = (Param){.n = named(false), .by_reference = true}; break;
    case F_CLASS: self.n = object; break;
    case F_STATIC: self.n = thin_meta; break;
    case F_CLASS_STATIC: self.n = class_meta; break;
    default: return f;
    }
    f.params[f.count++] = self;
    return f;
}

static ONE_VEC(Func) functions;

/* ---- Plans ---- */

typedef struct { IrSlotTy slot; uint32_t value, offset, size; } Part_;
typedef ONE_VEC(Part_) Parts;
enum { META_VALUE = 1000 };           /* parameter that is E.Type */

static void explode(Parts *out, Node *n, uint32_t v, uint32_t offset, IrConv direct, IrConv indirect, uint32_t generic) {
    if (generic & 1 && n->kind != N_TUPLE) {
        *ONE_PUSH(cx.arena, out) = (Part_){{.ty = ty_param(&cx, 0, 0, false), .conv = indirect}, v, offset, n->size};
        return;
    }
    if (n->kind == N_TUPLE) {
        uint32_t at = 0;
        for (uint32_t i = 0; i < n->count; ++i) {
            Node *part = n->parts[i];
            at = (at + part->align - 1) & ~(part->align - 1);
            if (generic >> i & 1)
                *ONE_PUSH(cx.arena, out) = (Part_){{.ty = ty_param(&cx, 0, 0, false), .conv = indirect}, v, offset + at, part->size};
            else explode(out, part, v, offset + at, direct, indirect, 0);
            at += part->size;
        }
        return;
    }
    *ONE_PUSH(cx.arena, out) = (Part_){{.ty = n->ty, .conv = n->memory ? indirect : direct}, v, offset, n->size};
}

static void write_pieces(FILE *f, const char *name, uint32_t id, uint32_t i, const AbiPiece *p, const AbiSpot *s, uint32_t n) {
    if (!n) return;
    fprintf(f, "static const Piece %s%u_%u[] = {", name, id, i);
    for (uint32_t j = 0; j < n; ++j) {
        CHECK(s[j].where <= ABI_STACK);
        fprintf(f, "{%u,%u,%u,%u,%u,%u,%u,%u},", p[j].offset, s[j].offset, (unsigned)s[j].where, s[j].reg,
                p[j].size, p[j].width, p[j].bits, p[j].cls == ABI_PAIR);
    }
    fputs("};\n", f);
}

static void describe(FILE *f, const Func *fn);

/* A half in front of integers that round down over it: the stock compiler
 * loses the integers of such a value itself when it optimizes. */
static bool overlaps(const Node *n) {
    const AbiPiece *pieces;
    uint32_t count;
    if (!n) return false;
    if ((n->kind == N_STRUCT || n->kind == N_TUPLE) && !n->memory &&
        !abi_explode(&cx, n->ty, NULL, &pieces, &count)) {
        for (uint32_t i = 0; i < n->count; ++i)
            if (!abi_explode(&cx, n->parts[i]->ty, NULL, &pieces, &count)) return overlaps(n->parts[i]);
        return true;
    }
    for (uint32_t i = 0; i < n->count; ++i)
        if (overlaps(n->parts[i])) return true;
    return false;
}

/* The smallest type that has no plan, with the names of its parts. */
static void blame(const Node *n) {
    const AbiPiece *pieces;
    uint32_t count;
    if (n->memory || abi_explode(&cx, n->ty, NULL, &pieces, &count)) return;
    bool inner = false;
    for (uint32_t i = 0; i < n->count; ++i) {
        const Node *part = n->parts[i];
        if (part->memory || abi_explode(&cx, part->ty, NULL, &pieces, &count)) continue;
        blame(part);
        inner = true;
    }
    if (inner) return;
    fprintf(stderr, " because of %s {", n->name);
    for (uint32_t i = 0; i < n->count; ++i) fprintf(stderr, " %s", n->parts[i]->name);
    fputs(" }", stderr);
}

static bool skip_async_pairs;

static bool plan_call(FILE *f, uint32_t id, const Func *fn) {
    bool lost = overlaps(fn->result) || overlaps(fn->error);
    for (uint32_t i = 0; i < fn->count; ++i) lost |= overlaps(fn->params[i].n);
    if (lost) return false;
    Parts in = {0}, out = {0};
    for (uint32_t i = 0; i < fn->count; ++i) {
        Param p = fn->params[i];
        if (p.by_reference)
            *ONE_PUSH(cx.arena, &in) = (Part_){{.ty = p.n->ty, .conv = IR_INDIRECT_INOUT}, i, 0, p.n->size};
        else if (p.generic)
            *ONE_PUSH(cx.arena, &in) = (Part_){{.ty = ty_param(&cx, 0, 0, false), .conv = IR_INDIRECT_IN_GUARANTEED}, i, 0, p.n->size};
        else explode(&in, p.n, i, 0, IR_IN_GUARANTEED, IR_INDIRECT_IN_GUARANTEED, 0);
    }
    if (fn->result) {
        if (fn->generic_results && fn->generic >= 0 && fn->result == fn->params[fn->generic].n)
            *ONE_PUSH(cx.arena, &out) = (Part_){{.ty = ty_param(&cx, 0, 0, false), .conv = IR_INDIRECT_OUT}, 0, 0, fn->result->size};
        else explode(&out, fn->result, 0, 0, IR_OUT_OWNED, IR_INDIRECT_OUT, fn->generic_results);
    }
    if (fn->throws == 3) {
        const Ty *type = fx_meta(&cx, ty_param(&cx, 0, fn->generic >= 0, false), TY_META_THICK);
        *ONE_PUSH(cx.arena, &in) = (Part_){{.ty = type, .conv = IR_IN_TRIVIAL}, META_VALUE + (fn->generic >= 0), 0, 8};
    }
    IrSlotTy *params = ONE_NEW_N(cx.arena, IrSlotTy, in.count), *results = ONE_NEW_N(cx.arena, IrSlotTy, out.count);
    for (uint32_t i = 0; i < in.count; ++i) params[i] = in.items[i].slot;
    for (uint32_t i = 0; i < out.count; ++i) results[i] = out.items[i].slot;
    bool t = fn->generic >= 0, e = fn->throws == 3;
    IrSlotTy error = {.conv = IR_OUT_OWNED};
    static const Dcl *protocols[] = {&builtin_error};
    if (fn->throws == 1)
        error.ty = reference((Ty){.kind = TY_EXIST, .as.exist = {.protos = protocols, .proto_count = 1}});
    else if (fn->throws == 2) error = (IrSlotTy){.ty = fn->error->ty, .conv = fn->error->memory ? IR_INDIRECT_OUT : IR_OUT_OWNED};
    else if (e) error = (IrSlotTy){.ty = ty_param(&cx, 0, t, false), .conv = IR_INDIRECT_OUT};
    const GenSig *generics = NULL;
    if (t || e) {
        GenReq req = {.kind = GEN_CONFORMS, .subject = e ? error.ty : NULL, .proto = &builtin_error};
        generics = fx_gen(&cx, &(GenSig){.params = (GenParam[2]){{0}}, .param_count = (uint32_t)t + e,
                                         .depth_counts = &(uint32_t){(uint32_t)t + e}, .depth_count = 1,
                                         .reqs = e ? &req : NULL, .req_count = e, .conf_count = e});
    }
    bool method = fn->form >= F_METHOD && fn->form <= F_CLASS_STATIC;
    IrSig sig = {.rep = fn->form == F_CLOSURE ? IR_REP_THICK : method ? IR_REP_METHOD : IR_REP_THIN,
                 .async = fn->async, .params = params, .param_count = in.count, .results = results,
                 .result_count = out.count, .error = fn->throws ? &error : NULL, .generics = generics};
    const AbiCall *c = abi_call(&cx, fx_sig(&cx, &sig));
    if (!c || c->stack_size > MAX_STACK) {
        fprintf(stderr, "refused %u: ", id);
        describe(stderr, fn);
        for (uint32_t i = 0; i < fn->count; ++i) blame(fn->params[i].n);
        if (fn->result) blame(fn->result);
        if (fn->error) blame(fn->error);
        fputc('\n', stderr);
        return false;
    }
    /* Unoptimized async callers of the stock compiler pass the second half
     * of an i128 on the stack, where not even its own callees expect it. */
    if (skip_async_pairs && fn->async)
        for (uint32_t i = 0; i < c->arg_count; ++i)
            for (uint32_t j = 0; j < c->args[i].count; ++j)
                if (c->args[i].pieces[j].cls == ABI_PAIR) return false;
    OneText text = {.arena = cx.scratch};
    abi_print(&text, c);
    CHECK(text.count && !memchr(text.items, '?', text.count));
    uint32_t indirect = out.count - c->results.count;
    for (uint32_t i = 0; i < c->arg_count; ++i)
        write_pieces(f, "a", id, i, c->args[i].pieces, c->args[i].spots, c->args[i].count);
    if (!c->results.indirect) write_pieces(f, "r", id, 0, c->results.pieces, c->results.spots, c->results.piece_count);
    bool value_error = fn->throws >= 2 && !c->error.indirect;
    if (value_error) write_pieces(f, "e", id, 0, c->error.pieces, c->error.spots, c->error.piece_count);
    fprintf(f, "static const Input in%u[] = {", id);
    uint32_t inputs = 0;
    for (uint32_t i = 0; i < c->arg_count; ++i) {
        const AbiArg *a = &c->args[i];
        uint32_t v = 0, offset = 0, size = 8;
        int kind = IN_ADDRESS;
        const Part_ *part = NULL;
        switch (a->kind) {
        case ABI_ARG_VALUE: case ABI_ARG_ADDRESS:
            if (a->ir_index < indirect) { kind = IN_RESULT; part = &out.items[a->index]; break; }
            part = &in.items[a->index];
            if (a->kind == ABI_ARG_VALUE) kind = IN_BYTES;
            if (part->value >= META_VALUE) { kind = IN_METADATA; v = part->value - META_VALUE; part = NULL; }
            break;
        case ABI_ARG_RESULT_ADDRESS: kind = IN_RESULTS; break;
        case ABI_ARG_ERROR_ADDRESS: kind = IN_ERROR; break;
        case ABI_ARG_CONTEXT: kind = IN_CONTEXT; break;
        case ABI_ARG_METADATA: kind = IN_METADATA; v = a->type->as.param.index; break;
        case ABI_ARG_WITNESS: kind = IN_WITNESS; break;
        case ABI_ARG_ASYNC_CONTEXT: continue;
        default: CHECK(!"argument kind");
        }
        if (part) { v = part->value; offset = part->offset; size = part->size; }
        fprintf(f, "{%d,%u,%u,%u,", kind, v, offset, size);
        if (a->count) fprintf(f, "a%u_%u,%u},", id, i, a->count);
        else fputs("0,0},", f);
        ++inputs;
    }
    fprintf(f, "{0}};\nstatic const Slice s%u[] = {", id);
    for (uint32_t i = 0; i < c->results.count; ++i) {
        const AbiResult *r = &c->results.slots[i];
        fprintf(f, "{%u,%u,%u},", out.items[r->index].offset, r->offset, r->size);
    }
    fprintf(f, "{0}};\nextern void cap%u%s(void), cal%u%s(void);\n#define CALL%u {in%u,%u,s%u,%u,%u,", id,
            fn->async ? "Tu" : "", id, fn->async ? "Tu" : "", id, id, inputs, id, c->results.count, c->results.size);
    if (!c->results.indirect && c->results.piece_count) fprintf(f, "r%u_0,%u,0,", id, c->results.piece_count);
    else fprintf(f, "0,0,%d,", c->results.indirect);
    fprintf(f, "%u,%d,", fn->throws ? (fn->throws == 1 ? 1u : 2u) : 0u, fn->throws >= 2 && c->error.indirect);
    if (value_error && c->error.piece_count) fprintf(f, "e%u_0,%u,", id, c->error.piece_count);
    else fputs("0,0,", f);
    fprintf(f, "%u,%u,%d,%d,%d,cap%u%s,%s%u%s}\n", fn->throws >= 2 ? fn->error->size : 8, c->stack_size, fn->async,
            method, fn->form == F_CLOSURE, id, fn->async ? "Tu" : "", fn->form == F_CLOSURE ? "0/*" : "cal", id,
            fn->form == F_CLOSURE ? "*/" : fn->async ? "Tu" : "");
    fprintf(f, "__asm__(\".text\\n.p2align 2\\n.globl _cap%u\\n_cap%u: mov w9, #%u\\nb _capture_common\\n\");\n", id, id, id);
    if (fn->async)
        fprintf(f, "__asm__(\".section __TEXT,__const\\n.p2align 3\\n.globl _cap%uTu\\n_cap%uTu: .long _cap%u - _cap%uTu\\n"
                   ".long 48\\n.text\\n\");\n", id, id, id, id);
    return true;
}

/* ---- The Swift side ---- */

static void type_name(FILE *f, const Func *fn, uint32_t i) {
    Param p = fn->params[i];
    if (p.by_reference) fputs("inout ", f);
    else if (p.n->function && p.n->kind == N_LEAF && p.n->size) fputs("@escaping ", f);
    fputs(p.generic ? "T" : p.n->name, f);
}

static void result_name(FILE *f, const Func *fn) {
    if (!fn->result) { fputs("Void", f); return; }
    if (fn->result->kind == N_TUPLE && fn->result != (fn->generic >= 0 ? fn->params[fn->generic].n : NULL)) {
        for (uint32_t j = 0; j < fn->result->count; ++j)
            fprintf(f, "%s%s", j ? ", " : "(", fn->generic_results >> j & 1 ? "T" : fn->result->parts[j]->name);
        fputc(')', f);
    } else fputs(fn->generic_results ? "T" : fn->result->name, f);
}

static bool has_self(const Func *fn) { return fn->form >= F_METHOD && fn->form <= F_CLASS_STATIC; }

static void effects(FILE *f, const Func *fn) {
    if (fn->async) fputs(" async", f);
    if (fn->throws == 1) fputs(" throws", f);
    else if (fn->throws == 2) fprintf(f, " throws(%s)", fn->error->name);
    else if (fn->throws == 3) fputs(" throws(E)", f);
    fputs(" -> ", f);
    result_name(f, fn);
}

static void describe(FILE *f, const Func *fn) {
    fprintf(f, "form %d (", (int)fn->form);
    for (uint32_t i = 0; i < fn->count; ++i) { if (i) fputs(", ", f); type_name(f, fn, i); }
    fputc(')', f);
    effects(f, fn);
}

static void header(FILE *f, const char *prefix, uint32_t id, const Func *fn) {
    uint32_t n = fn->count - has_self(fn);
    const char *extension = NULL, *modifier = "";
    char name[8];
    switch (fn->form) {
    case F_METHOD: extension = fn->params[n].n->name; break;
    case F_MUTATING: extension = fn->params[n].n->name; modifier = "mutating "; break;
    case F_CLASS: extension = "C"; modifier = "final "; break;
    case F_STATIC: extension = "Int"; modifier = "static "; break;
    case F_CLASS_STATIC: extension = "C"; modifier = "static "; break;
    default: break;
    }
    if (extension) fprintf(f, "extension %s { ", extension);
    snprintf(name, sizeof(name), "%s%u", prefix, id);
    fprintf(f, "%s@_silgen_name(\"%s\") %sfunc %s", !strcmp(prefix, "cal") ? "@inline(never) " : "", name, modifier, name);
    bool t = fn->generic >= 0, e = fn->throws == 3;
    if (t || e) fprintf(f, "<%s%s%s>", t ? "T" : "", t && e ? ", " : "", e ? "E: Error" : "");
    fputc('(', f);
    for (uint32_t i = 0; i < n; ++i) {
        fprintf(f, "%s_ a%u: ", i ? ", " : "", i);
        type_name(f, fn, i);
    }
    if (e) fprintf(f, "%s_ e: E.Type", n ? ", " : "");
    fputc(')', f);
    effects(f, fn);
}

static void body(FILE *f, const Func *fn) {
    fputs(" {\n", f);
    for (uint32_t i = 0; i < fn->count; ++i) {
        Param p = fn->params[i];
        char name[40];
        snprintf(name, sizeof(name), "a%u", i);
        if (has_self(fn) && i + 1 == fn->count) snprintf(name, sizeof(name), "self");
        fprintf(f, "    expect(eq%u(%s%s%s, at(0, %u, Bx%u.self).v), 0, %u)\n", p.n->id, name, p.generic ? " as! " : "", p.generic ? p.n->name : "", i, p.n->id, i);
    }
    if (fn->throws) {
        fputs("    if is_throwing() { throw ", f);
        if (fn->throws == 1) fputs("at(4, 0, (any Error).self) }\n", f);
        else fprintf(f, "at(4, 0, Bx%u.self).v%s }\n", fn->error->id, fn->throws == 3 ? " as! E" : "");
    }
    if (!fn->result) { fputs("}", f); return; }
    fprintf(f, "    let r = at(2, 0, Bx%u.self).v\n    return ", fn->result->id);
    if (!fn->generic_results) fputs("r\n}", f);
    else if (fn->result == fn->params[fn->generic].n) fputs("r as! T\n}", f);
    else {
        for (uint32_t j = 0; j < fn->result->count; ++j)
            fprintf(f, "%sr.%u%s", j ? ", " : "(", j, fn->generic_results >> j & 1 ? " as! T" : "");
        fputs(")\n}", f);
    }
}

static void swift_call(FILE *f, uint32_t id, const Func *fn) {
    uint32_t n = fn->count - has_self(fn);
    bool closure = fn->form == F_CLOSURE;
    if (closure) {
        fprintf(f, "typealias F%u = (", id);
        for (uint32_t i = 0; i < n; ++i) { if (i) fputs(", ", f); type_name(f, fn, i); }
        fputc(')', f);
        effects(f, fn);
        fprintf(f, "\nstruct BF%u { var f: F%u }\n@inline(never) func make%u(_ o: C) -> BF%u {\n    return BF%u(f: { (", id, id, id, id, id);
        for (uint32_t i = 0; i < n; ++i) { fprintf(f, "%sa%u: ", i ? ", " : "", i); type_name(f, fn, i); }
        fputc(')', f);
        effects(f, fn);
        fputs(" in\n    expect(o === objects[1], 0, 99)\n    ", f);
        FILE *tmp = f;
        fputs("func inner(", tmp);
        for (uint32_t i = 0; i < n; ++i) { fprintf(f, "%s_ a%u: ", i ? ", " : "", i); type_name(f, fn, i); }
        fputc(')', f);
        effects(f, fn);
        body(f, fn);
        fputs("\n    return ", f);
        if (fn->throws) fputs("try ", f);
        if (fn->async) fputs("await ", f);
        fputs("inner(", f);
        for (uint32_t i = 0; i < n; ++i) fprintf(f, "%s%sa%u", i ? ", " : "", fn->params[i].by_reference ? "&" : "", i);
        fputs(")\n    })\n}\n", f);
    } else {
        header(f, "cap", id, fn);
        fputs(has_self(fn) ? " }\n" : "\n", f);
        header(f, "cal", id, fn);
        body(f, fn);
        fputs(has_self(fn) ? " }\n" : "\n", f);
    }
    fprintf(f, "@inline(never) func run%u(_ fails: Bool) async {\n    var r = R(s: %u)\n", id, id * 31 + 7);
    for (uint32_t i = 0; i < fn->count; ++i) {
        Param p = fn->params[i];
        const char *how = p.by_reference || (has_self(fn) && i + 1 == fn->count && fn->form == F_MUTATING) ? "var" : "let";
        fprintf(f, "    %s a%u = mk%u(&r); put(0, %u, Bx%u(v: a%u))\n", how, i, p.n->id, i, p.n->id, i);
    }
    if (fn->result) fprintf(f, "    put(2, 0, Bx%u(v: mk%u(&r)))\n", fn->result->id, fn->result->id);
    if (fn->throws == 1) fputs("    let wanted: any Error = failure\n    put(4, 0, wanted)\n", f);
    else if (fn->throws) fprintf(f, "    let wanted = mk%u(&r)\n    put(4, 0, Bx%u(v: wanted))\n", fn->error->id, fn->error->id);
    if (fn->generic >= 0) fprintf(f, "    put(6, 0, (%s).self as Any.Type)\n", fn->params[fn->generic].n->name);
    if (fn->throws == 3)
        fprintf(f, "    let k = unsafeBitCast(%s.self as any Error.Type, to: (UInt, UInt).self)\n"
                   "    value_at(6, 0).storeBytes(of: k.0, toByteOffset: %d, as: UInt.self)\n"
                   "    value_at(6, 0).storeBytes(of: k.1, toByteOffset: 24, as: UInt.self)\n", fn->error->name, fn->generic >= 0 ? 8 : 0);
    fprintf(f, "    begin_call(%u, fails)\n", id);
    if (closure) fprintf(f, "    let fn = unsafeBitCast((capture_code(%u), objects[2]), to: BF%u.self)\n", id, id);
    const char *indent = "    ";
    if (fn->throws) { fputs("    do {\n", f); indent = "        "; }
    fprintf(f, "%s%s%s%s", indent, fn->result ? "let got = " : "", fn->throws ? "try " : "", fn->async ? "await " : "");
    if (closure) fputs("fn.f(", f);
    else {
        if (fn->form == F_STATIC) fputs("Int.", f);
        else if (has_self(fn)) fprintf(f, "a%u.", n);
        fprintf(f, "cap%u(", id);
    }
    for (uint32_t i = 0; i < n; ++i) fprintf(f, "%s%sa%u", i ? ", " : "", fn->params[i].by_reference ? "&" : "", i);
    if (fn->throws == 3) fprintf(f, "%s%s.self", n ? ", " : "", fn->error->name);
    fprintf(f, ")\n%sexpect(!fails, 3, 0)\n", indent);
    if (fn->result) fprintf(f, "%sexpect(eq%u(got, at(2, 0, Bx%u.self).v), 1, 0)\n", indent, fn->result->id, fn->result->id);
    if (fn->throws == 1) fputs("    } catch { expect(fails && same(error, wanted), 2, 0) }\n", f);
    else if (fn->throws) fprintf(f, "    } catch { expect(fails && eq%u(error, wanted), 2, 0) }\n", fn->error->id);
    fprintf(f, "    check_words(%s)\n", closure ? "unsafeBitCast(objects[2], to: UInt64.self)" : "0");
    for (uint32_t i = 0; i < fn->count; ++i)
        fprintf(f, "    expect(eq%u(a%u, at(1, %u, Bx%u.self).v), 4, %u)\n", fn->params[i].n->id, i, i, fn->params[i].n->id, i);
    if (closure) fprintf(f, "    let stock = unsafeBitCast(make%u(objects[1]), to: (UInt64, UInt64).self)\n    perform(%u, stock.0, stock.1)\n", id, id);
    else fprintf(f, "    perform(%u, 0, 0)\n", id);
    if (fn->throws == 1) fputs("    if fails { expect(same(at(5, 0, (any Error).self), wanted), 6, 0) }\n", f);
    else if (fn->throws) fprintf(f, "    if fails { expect(eq%u(at(5, 0, Bx%u.self).v, wanted), 6, 0) }\n", fn->error->id, fn->error->id);
    if (fn->result) fprintf(f, "    if !fails { expect(eq%u(at(3, 0, Bx%u.self).v, at(2, 0, Bx%u.self).v), 5, 0) }\n",
                            fn->result->id, fn->result->id, fn->result->id);
    fputs("}\n", f);
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    seed = strtoull(argv[1], NULL, 10);
    uint32_t count = (uint32_t)strtoul(argv[2], NULL, 10);
    Arena arena, scratch;
    arena_init(&arena, 1 << 20);
    arena_init(&scratch, 1 << 16);
    OneModule module = {.arena = &arena};
    cx = (OneCx){.arena = &arena, .scratch = &scratch, .module = &module};
    make_leaves();
    for (uint32_t i = 0; i < 45; ++i) compose();
    bool sizes = !strcmp(argv[3], "sizes");
    skip_async_pairs = !strcmp(argv[3], "calls-Onone");
    uint32_t given_sizes = nodes.count;
    /* Tuples made for a signature follow the types that need a measurement. */
    static uint32_t measured[4096][2];
    if (!sizes)
        for (uint32_t i = 0, id, a, b; scanf("%u %u %u", &id, &a, &b) == 3; ++i) {
            CHECK(id == i && i < 4096);
            measured[i][0] = a;
            measured[i][1] = b;
        }
    for (uint32_t i = 0; i < given_sizes; ++i) {
        Node *n = nodes.items[i];
        if (!sizes) {
            if (n->kind == N_LEAF && (n->size != measured[i][0] || n->align != measured[i][1])) {
                fprintf(stderr, "%s has size %u, alignment %u\n", n->name, measured[i][0], measured[i][1]);
                return 1;
            }
            n->size = measured[i][0];
            n->align = measured[i][1];
            lower(n);
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t first = nodes.count;
        uint64_t before = seed;
        *ONE_PUSH(&arena, &functions) = function();
        seed = before * 31 + i + 1;
        if (!sizes)
            for (uint32_t j = first; j < nodes.count; ++j) {
                nodes.items[j]->size = measured[j][0];
                nodes.items[j]->align = measured[j][1];
                lower(nodes.items[j]);
            }
    }
    FILE *s = fopen(sizes ? "Sizes.swift" : "Calls.swift", "w");
    CHECK(s);
    declarations(s);
    if (sizes) {
        fputs("func size<T>(_ i: Int, _ t: T.Type) { print(i, MemoryLayout<T>.size, MemoryLayout<T>.alignment) }\n"
              "@main enum Main { static func main() {\n", s);
        for (uint32_t i = 0; i < nodes.count; ++i) fprintf(s, "    size(%u, Bx%u.self)\n", i, i);
        fputs("} }\n", s);
        CHECK(!fclose(s));
        return 0;
    }
    values(s);
    fputs("nonisolated(unsafe) let failure: any Error = { let e: any Error = EE(a: 7, b: \"seven\")\n"
          "    let u = unsafeBitCast(e, to: Unmanaged<AnyObject>.self); for _ in 0..<100000 { _ = u.retain() }; return e }()\n"
          "@_silgen_name(\"value_at\") func value_at(_ kind: UInt32, _ i: UInt32) -> UnsafeMutableRawPointer\n"
          "@_silgen_name(\"begin_call\") func begin_c(_ id: UInt32, _ fails: UInt32)\n@_silgen_name(\"is_throwing\") func throwing_c() -> UInt32\n"
          "@_silgen_name(\"expect\") func expect_c(_ ok: UInt32, _ what: UInt32, _ i: UInt32)\n@_silgen_name(\"check_words\") func check_words(_ context: UInt64)\n"
          "@_silgen_name(\"capture_code\") func capture_code(_ id: UInt32) -> UInt64\n@_silgen_name(\"perform\") func perform(_ id: UInt32, _ code: UInt64, _ context: UInt64)\n"
          "@_silgen_name(\"finish\") func finish() -> Int32\n"
          "@inline(never) func at<T>(_ kind: UInt32, _ i: UInt32, _ t: T.Type) -> T { value_at(kind, i).assumingMemoryBound(to: T.self).pointee }\n"
          "@inline(never) func put<T>(_ kind: UInt32, _ i: UInt32, _ v: T) { value_at(kind, i).initializeMemory(as: T.self, repeating: v, count: 1) }\n", s);
    FILE *c = fopen("Plans.c", "w");
    CHECK(c);
    fputs("#include \"swift_calls.h\"\n", c);
    uint32_t used = 0;
    static uint32_t throwing[4096];
    for (uint32_t i = 0; i < functions.count; ++i) {
        if (!plan_call(c, used, &functions.items[i])) continue;
        fprintf(s, "// %u ", used);
        describe(s, &functions.items[i]);
        fputc('\n', s);
        swift_call(s, used, &functions.items[i]);
        throwing[used++] = functions.items[i].throws;
    }
    fputs("const Call calls[] = {", c);
    for (uint32_t i = 0; i < used; ++i) fprintf(c, "CALL%u,", i);
    fprintf(c, "};\nconst uint32_t call_count = %u;\n", used);
    fputs("func all() async {\n", s);
    for (uint32_t i = 0; i < used; ++i) {
        fprintf(s, "    await run%u(false)\n", i);
        if (throwing[i]) fprintf(s, "    await run%u(true)\n", i);
    }
    fputs("}\n@main enum Main { static func main() async {\n    await Task.detached { await all() }.value\n    exit(finish())\n} }\n"
          "@_silgen_name(\"exit\") func exit(_ code: Int32) -> Never\n"
          "func begin_call(_ id: UInt32, _ fails: Bool) { begin_c(id, fails ? 1 : 0) }\nfunc is_throwing() -> Bool { throwing_c() != 0 }\n"
          "func expect(_ ok: Bool, _ what: UInt32, _ i: UInt32) { expect_c(ok ? 1 : 0, what, i) }\n", s);
    CHECK(!fclose(s) && !fclose(c));
    arena_free(&scratch);
    arena_free(&arena);
    return 0;
}

/*
 * Coroutine accessors against the stock compiler.
 *
 *   coro lib|client|stock SEED COUNT         the Swift sources, on stdout
 *   coro callee|caller SEED COUNT SUBSCRIPT GENERIC OUT.o   our objects, given the symbols of the library's subscripts
 *
 * The library has a struct Q with COUNT fields of generated types T0, T1, ... and an accessor of each kind for every
 * field. The client uses all of them, directly and through the probes in the caller object, and prints what it sees.
 * Whoever wrote the accessors and the probes, the output must be the same.
 */
#include "em.h"
#include "fixture.h"

/* ---- The types ---- */

enum { FIELDS = 8, MAX_TYPES = 400 };
typedef struct Kind { char fields[FIELDS + 1]; uint32_t offset, size, align; const Ty *ty; } Kind;
static Kind kinds[MAX_TYPES];
static uint32_t kind_count, state;

static uint32_t rnd(uint32_t n) {
    state = state * 1103515245u + 12345u;
    return (state >> 16) % n;
}

static const struct { char code; const char *swift, *builtin; uint32_t size; } codes[] = {
    {'i', "Int64", "Int64", 8}, {'w', "Int32", "Int32", 4}, {'h', "Int16", "Int16", 2}, {'b', "Int8", "Int8", 1},
    {'B', "Bool", "Int1", 1}, {'f', "Float", "FPIEEE32", 4}, {'d', "Double", "FPIEEE64", 8},
    {'q', "UInt128", "Int128", 16}, {'v', "SIMD4<Float>", "Vec4xFPIEEE32", 16},
};
enum { CODES = sizeof(codes) / sizeof(codes[0]) };

static uint32_t code_of(char c) {
    for (uint32_t i = 0; i < CODES; ++i)
        if (codes[i].code == c) return i;
    exit(3);
}

static uint32_t up(uint32_t n, uint32_t align) { return (n + align - 1) & ~(align - 1); }

static void make_kinds(uint32_t seed, uint32_t count) {
    static const char *const fixed[] = {
        "i", "ii", "iii", "iiii", "iiiii", "d", "ddd", "dddd", "ddddd", "idid", "ididd", "bbbbbbbb", "ffff", "Bhw", "",
        "fifi", "ddfd", "iiBd", "B", "b", "q", "f", "qi", "iq", "qq", "qii", "dqi", "ddq", "idqi", "v", "iv", "vvvv", "Bbh",
    };
    kind_count = count;
    state = seed;
    uint32_t at = 16;                                /* behind p0 and p1 */
    for (uint32_t k = 0; k < count; ++k) {
        Kind *t = &kinds[k];
        if (k < sizeof(fixed) / sizeof(fixed[0])) {
            strcpy(t->fields, fixed[k]);
        } else {
            uint32_t n = 1 + rnd(FIELDS);
            for (uint32_t i = 0; i < n; ++i) t->fields[i] = codes[rnd(CODES)].code;
        }
        t->align = 1;
        for (const char *c = t->fields; *c; ++c) {
            uint32_t size = codes[code_of(*c)].size;
            t->size = up(t->size, size) + size;
            if (size > t->align) t->align = size;
        }
        t->offset = at = up(at, t->align);
        at += t->size;
    }
}

/* ---- The Swift sources ---- */

static const char *one_seen(uint32_t k) {
    static char text[80];
    snprintf(text, sizeof(text), "withUnsafeBytes(of: &v%u) { seen($0.baseAddress!, tag) }", k);
    return text;
}

static void write_library(void) {
    printf("nonisolated(unsafe) var entries: [String] = []\n"
           "@_cdecl(\"m_note\") public func note(_ x: Int) { last = x; entries.append(\"\\(x)\") }\n"
           "@_cdecl(\"m_real\") public func real(_ x: Double) { entries.append(\"\\(x)\") }\n"
           "@_cdecl(\"m_seen\") public func seen(_ p: UnsafeRawPointer, _ tag: Int) {\n"
           "    entries.append(\"\\(p.load(as: UInt8.self)):\\(tag)\")\n}\n"
           "@_silgen_name(\"m_kind\") public func kind<T>(_ x: T, _ tag: Int) { entries.append(\"\\(T.self) \\(x) \\(tag)\") }\n"
           "public func taken() -> [String] { defer { entries = [] }; return entries }\n");
    for (uint32_t k = 0; k < kind_count; ++k) {
        printf("public struct T%u {\n    public init() {}\n", k);
        for (uint32_t i = 0; kinds[k].fields[i]; ++i) {
            uint32_t c = code_of(kinds[k].fields[i]);
            printf("    public var f%u: %s = %s\n", i, codes[c].swift, codes[c].code == 'B' ? "false" : codes[c].code == 'v' ? ".zero" : "0");
        }
        printf("}\n");
    }
    /* T4 has five words: as a value it goes by the address of a copy, which `view` reads behind its yield. */
    printf("nonisolated(unsafe) var last = 0\n"
           "@_cdecl(\"m_last\") public func lastNote() -> Int { last }\n"
           "@_silgen_name(\"m_take\") public func take(_ x: T4) { note(Int(x.f0)) }\n"
           "public extension T4 {\n    var view: Int64 { _read { defer { note(Int(f4)); note(Int(f0)) }; yield f1 } }\n"
           "    var deep: Int64 { _read { yield view } }\n}\n");
    printf("public struct Q {\n    public init() {}\n    public var p0 = 0, p1 = 0\n");
    for (uint32_t k = 0; k < kind_count; ++k) printf("    public var v%u = T%u()\n", k, k);
    for (uint32_t k = 0; k < kind_count; ++k) {
        printf("    public var r%u: T%u { _read { var tag = 2; defer { note(tag) }; yield v%u; tag = 1 } }\n", k, k, k);
        printf("    public var m%u: T%u { get { v%u } _modify {\n"
               "        var tag = 2\n        defer { %s }\n        yield &v%u\n        tag = 1\n    } }\n",
               k, k, k, kinds[k].size ? one_seen(k) : "note(tag)", k);
        printf("    public var t%u: T%u { get { v%u } _modify {\n"
               "        var copy = v%u, tag = 2\n        defer { v%u = copy; note(tag) }\n        yield &copy\n        tag = 1\n    } }\n",
               k, k, k, k, k);
        printf("    public var n%u: T%u { get { v%u } _modify { yield &m%u } }\n", k, k, k, k);
    }
    printf("    public subscript(k: Int, x: Double, on: Bool, a: Int, b: Int, c: Int, d: Int, e: Int, f: Int, g: Int, h: Int) -> Int {\n"
           "        get { on ? p0 : p1 }\n"
           "        _modify {\n"
           "            var tag = 2\n"
           "            defer { withUnsafeBytes(of: on ? p0 : p1) { seen($0.baseAddress!, tag) }; note(k); note(h); real(x) }\n"
           "            if on { yield &p0 } else { yield &p1 }\n"
           "            tag = 1\n"
           "        }\n    }\n"
           "    public subscript<T>(lend x: T) -> T { _read { var tag = 2; defer { kind(x, tag) }; yield x; tag = 1 } }\n}\n");
}

static void write_value(const char *name, uint32_t k, uint32_t salt) {
    for (uint32_t i = 0; kinds[k].fields[i]; ++i) {
        uint32_t n = k * 7 + i * 3 + salt;
        printf("    %s.f%u = ", name, i);
        switch (kinds[k].fields[i]) {
        case 'i': printf("%llu\n", 0x0102030405060708ull + n * 0x1111111111ull); break;
        case 'w': printf("-%u\n", 70000 + n); break;
        case 'h': printf("-%u\n", 300 + n); break;
        case 'b': printf("-%u\n", n % 100 + 1); break;
        case 'B': printf("%s\n", n & 1 ? "true" : "false"); break;
        case 'f': case 'd': printf("%u.25\n", n); break;
        case 'q': printf("UInt128(%u) << 65 | %u\n", n + 1, n); break;
        default: printf("[%u, %u.5, 3, -%u]\n", n, n, n + 1);
        }
    }
}

static void write_client(void) {
    printf("import M\nstruct Stop: Error {}\n"
           "@inline(never) func show<T>(_ x: T) { print(x, terminator: \" \") }\n"
           "@inline(never) func check(_ stop: Bool) throws { if stop { throw Stop() } }\n"
           "@_silgen_name(\"probe_g\") func probeG<T>(_ x: T, _ q: UnsafeRawPointer, _ stop: Bool)\n"
           "@_silgen_name(\"probe_view\") func probeView(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer)\n"
           "@inline(never) func look<T>(_ x: T, _ stop: Bool) throws { show(x); try check(stop) }\n"
           "func runGeneric<T>(_ x: T) {\n    var q = Q()\n    for stop in [false, true] {\n"
           "        do { try look(q[lend: x], stop) } catch {}; done(\"generic\")\n"
           "        probeG(x, &q, false); print(\"generic probe\", taken().sorted())   // a copy may be used behind the end\n    }\n}\n"
           "final class Counted { static nonisolated(unsafe) var n = 0; init() { Self.n += 1 }; deinit { Self.n -= 1 } }\n"
           "@inline(never) func done(_ what: String) { print(what, taken()) }\n"
           "@inline(never) func grow(_ x: inout Int, _ by: Int, _ stop: Bool) throws { x += by; try check(stop) }\n");
    for (uint32_t k = 0; k < kind_count; ++k) {
        printf("@_silgen_name(\"probe_r%u\") func probeR%u(_ q: UnsafeRawPointer, _ out: UnsafeMutableRawPointer)\n", k, k);
        printf("@_silgen_name(\"probe_m%u\") func probeM%u(_ q: UnsafeMutableRawPointer, _ x: UnsafeRawPointer, _ stop: Bool)\n", k, k);
        printf("@inline(never) func look%u(_ x: T%u, _ stop: Bool) throws { show(x); try check(stop) }\n", k, k);
        printf("@inline(never) func put%u(_ x: inout T%u, _ y: T%u, _ stop: Bool) throws { show(x); x = y; try check(stop) }\n", k, k, k);
        printf("@inline(never) func run%u() {\n    var q = Q(), x = T%u(), y = T%u()\n", k, k, k);
        write_value("x", k, 1);
        write_value("y", k, 2);
        printf("    q.v%u = x\n    show(q.r%u); done(\"read\")\n", k, k);
        for (uint32_t stop = 0; stop < 2; ++stop) {
            const char *s = stop ? "true" : "false";
            printf("    do { try look%u(q.r%u, %s) } catch {}; done(\"look\")\n", k, k, s);
            printf("    do { try put%u(&q.m%u, y, %s) } catch {}; show(q.v%u); done(\"modify\")\n", k, k, s, k);
            printf("    do { try put%u(&q.t%u, x, %s) } catch {}; show(q.v%u); done(\"copy\")\n", k, k, s, k);
            printf("    do { try put%u(&q.n%u, y, %s) } catch {}; show(q.v%u); done(\"nested\")\n", k, k, s, k);
            printf("    probeM%u(&q, &x, %s); show(q.v%u); done(\"probe\")\n", k, s, k);
        }
        printf("    y = T%u(); probeR%u(&q, &y); show(y); done(\"probe read\")\n}\n", k, k);
    }
    printf("@main enum Main { static func main() {\n    for _ in 0..<2 {\n");
    for (uint32_t k = 0; k < kind_count; ++k) printf("        run%u()\n", k);
    printf("        var q = Q()\n        for i in 0..<6 {\n"
           "            do { try grow(&q[i, Double(i) + 0.5, i %% 2 == 0, 1, 2, 3, 4, 5, 6, 7, i + 80], i + 10, i > 3) } catch {}\n"
           "            show(q.p0); show(q.p1); done(\"subscript\")\n        }\n"
           "        runGeneric(7); runGeneric(\"a text that is too long for one word\"); runGeneric((1.5, UInt128(9), [\"x\"]))\n"
           "        var a = T4(), b = T4()\n        a.f0 = 11; a.f1 = 12; a.f4 = 15; b.f0 = 21; b.f1 = 22; b.f4 = 25\n"
           "        probeView(&a, &b); show(a.deep); print(\"view\", taken().sorted())\n"
           "        runGeneric([Counted(), Counted()].count); runGeneric([1: Counted()].keys.first); print(Counted.n)\n    }\n} }\n");
}

/* The probes in Swift, for the programs that take the accessors of either side and none of our callers. */
static void write_stock(void) {
    printf("import M\nstruct Stop: Error {}\n"
           "@inline(never) func put<T>(_ x: inout T, _ y: T, _ stop: Bool) throws { x = y; if stop { throw Stop() } }\n"
           "@inline(never) func look<T>(_ x: T, _ stop: Bool) throws { kind(x, 7); if stop { throw Stop() } }\n"
           "@_silgen_name(\"probe_g\") public func probeG<T>(_ x: T, _ q: UnsafeRawPointer, _ stop: Bool) {\n"
           "    do { try look(q.assumingMemoryBound(to: Q.self).pointee[lend: x], stop) } catch {}\n}\n"
           "@inline(never) func between(_ x: Int64, _ b: T4) { take(b); note(Int(x)) }\n"
           "@_silgen_name(\"probe_view\") public func probeView(_ a: UnsafeRawPointer, _ b: UnsafeRawPointer) {\n"
           "    between(a.assumingMemoryBound(to: T4.self).pointee.view, b.assumingMemoryBound(to: T4.self).pointee)\n}\n");
    for (uint32_t k = 0; k < kind_count; ++k)
        printf("@_silgen_name(\"probe_r%u\") public func probeR%u(_ q: UnsafeRawPointer, _ out: UnsafeMutableRawPointer) {\n"
               "    out.assumingMemoryBound(to: T%u.self).pointee = q.assumingMemoryBound(to: Q.self).pointee.r%u\n}\n"
               "@_silgen_name(\"probe_m%u\") public func probeM%u(_ q: UnsafeMutableRawPointer, _ x: UnsafeRawPointer, _ stop: Bool) {\n"
               "    do { try put(&q.assumingMemoryBound(to: Q.self).pointee.m%u, x.assumingMemoryBound(to: T%u.self).pointee, stop) } catch {}\n}\n",
               k, k, k, k, k, k, k, k);
}

/* ---- Our objects ---- */

static OneCx *cx;
static const Ty *bit, *byte, *word, *real, *token;
static IrModule ir;

static IrBlock *block(IrFunc *f) {
    IrBlock *b = ONE_NEW(cx->arena, IrBlock);
    b->id = f->block_count++;
    b->func = f;
    *ONE_PUSH(cx->arena, &f->blocks) = b;
    return b;
}

static IrValue *value(IrBlock *b, const Ty *ty, bool is_addr, IrInst *def) {
    IrValue *v = ONE_NEW(cx->arena, IrValue);
    *v = (IrValue){.ty = ty, .is_addr = is_addr, .block = b, .def = def, .id = b->func->value_count++};
    if (def) {
        IrValue **results = ONE_NEW_N(cx->arena, IrValue *, def->result_count + 1);
        for (uint32_t i = 0; i < def->result_count; ++i) results[i] = def->results[i];
        v->index = def->result_count;
        results[def->result_count++] = v;
        def->results = results;
    } else {
        v->index = b->params.count;
        *ONE_PUSH(cx->arena, &b->params) = v;
    }
    return v;
}

#define ARGS(...) (IrValue *[]){__VA_ARGS__}, (uint32_t)(sizeof((IrValue *[]){__VA_ARGS__}) / sizeof(IrValue *))
static IrInst *add(IrBlock *b, IrOp op, IrValue *const *args, uint32_t count) {
    IrInst *i = ONE_NEW(cx->arena, IrInst);
    *i = (IrInst){.op = op, .block = b, .prev = b->last, .operand_count = count, .operands = ONE_NEW_N(cx->arena, IrValue *, count + 1)};
    for (uint32_t j = 0; j < count; ++j) {
        i->operands[j] = args[j];
        ++args[j]->uses;
    }
    if (b->last) b->last->next = i;
    else b->first = i;
    b->last = i;
    return i;
}

static IrFunc *declare(const char *symbol, const IrSig *sig, bool here) {
    IrFunc *f = ONE_NEW(cx->arena, IrFunc);
    *f = (IrFunc){.module = &ir, .symbol = symbol, .linkage = here ? IR_PUBLIC : IR_EXTERNAL, .sig = sig,
                  .stage = IR_CANONICAL, .is_declaration = !here, .id = ir.funcs.count};
    *ONE_PUSH(cx->arena, &ir.funcs) = f;
    if (here) {
        IrBlock *b = block(f);
        for (uint32_t i = 0; i < sig->param_count; ++i) value(b, sig->params[i].ty, ir_conv_is_addr(sig->params[i].conv), NULL);
    }
    return f;
}

static const IrSig *plain(IrRep rep, const IrSlotTy *params, uint32_t count) {
    return fx_sig(cx, &(IrSig){.rep = rep, .params = params, .param_count = count});
}
static const IrSig *accessor(const IrSlotTy *params, uint32_t count, const Ty *ty, IrConv conv) {
    IrSlotTy yield = {.ty = ty, .conv = conv};
    return fx_sig(cx, &(IrSig){.rep = IR_REP_METHOD, .coro = IR_CORO_YIELD_ONCE, .params = params, .param_count = count,
                               .yields = &yield, .yield_count = 1});
}
#define SLOTS(...) (IrSlotTy[]){__VA_ARGS__}, (uint32_t)(sizeof((IrSlotTy[]){__VA_ARGS__}) / sizeof(IrSlotTy))
#define SELF_READ {.ty = byte, .conv = IR_INDIRECT_IN_GUARANTEED}
#define SELF_MODIFY {.ty = byte, .conv = IR_INDIRECT_INOUT}

static IrValue *number(IrBlock *b, const Ty *ty, uint32_t n) {
    IrInst *i = add(b, IR_INTEGER_LITERAL_OP, NULL, 0);
    i->at.ty = ty;
    i->at.text = sv_from_cstr(one_printf(cx->arena, "%u", n));
    return value(b, ty, false, i);
}

static IrInst *call(IrBlock *b, IrOp op, IrFunc *f, IrValue *const *args, uint32_t count) {
    IrInst *ref = add(b, IR_FUNCTION_REF_OP, NULL, 0);
    ref->at.func = f;
    IrValue *in[16] = {value(b, fx_type(cx, (Ty){.kind = TY_LFUNC, .flags = TY_HAS_LOWERED, .as.lfunc = f->sig}, fx_fixed(8, 8)), false, ref)};
    CHECK(count < 15);
    for (uint32_t i = 0; i < count; ++i) in[i + 1] = args[i];
    return add(b, op, in, count + 1);
}

static IrFunc *note, *real_note, *seen;
static void end(IrBlock *b, bool early) { add(b, early ? IR_UNWIND_OP : IR_RETURN_OP, NULL, 0); }

static IrValue *field(IrBlock *b, IrValue *self, uint32_t offset, const Ty *ty) {
    return value(b, ty, true, add(b, IR_INDEX_ADDR_OP, ARGS(self, number(b, word, offset))));
}
static IrValue *local(IrBlock *b, const Ty *ty) {
    IrInst *i = add(b, IR_ALLOC_STACK_OP, NULL, 0);
    i->at.ty = ty;
    return value(b, ty, true, i);
}
static void move(IrBlock *b, IrValue *from, IrValue *to) {
    IrInst *load = add(b, IR_LOAD_OP, &from, 1);
    load->at.flags = IR_F_TRIVIAL;
    add(b, IR_STORE_OP, ARGS(value(b, from->ty, false, load), to))->at.flags = IR_F_TRIVIAL;
}

static void branch(IrInst *term, IrBlock *yes, IrBlock *no, uint32_t own, uint32_t each) {
    term->at.succ_count = 2;
    term->at.succs = ONE_NEW_N(cx->arena, IrSucc, 2);
    term->at.succs[0] = (IrSucc){.block = yes, .first = own, .count = each};
    term->at.succs[1] = (IrSucc){.block = no, .first = own + each, .count = each};
}

static const char *symbol(char what, uint32_t k, char kind) {
    char name[16], type[16];
    snprintf(name, sizeof(name), "%c%u", what, k);
    snprintf(type, sizeof(type), "T%u", k);
    return one_printf(cx->arena, "$s1M1QV%zu%sAA%zu%sVv%c", strlen(name), name, strlen(type), type, kind);
}

static const Ty *padding(uint32_t size, uint32_t align) {
    return fx_record(cx, fx_decl(cx, DCL_STRUCT, "Padding", 0, NULL), NULL, 0, NULL, NULL, 0, size, align);
}

static IrFunc *read_accessor(uint32_t k, bool here) {
    const Ty *ty = kinds[k].ty;
    IrFunc *f = declare(symbol('r', k, 'r'), accessor(SLOTS(SELF_READ), ty, IR_IN_TRIVIAL), here);
    if (!here) return f;
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrValue *at = field(b, b->params.items[0], kinds[k].offset, ty);
    branch(add(b, IR_YIELD_OP, ARGS(value(b, ty, false, add(b, IR_LOAD_BORROW_OP, &at, 1)))), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        call(next[i], IR_APPLY_OP, note, ARGS(number(next[i], word, i + 1)));
        end(next[i], i);
    }
    return f;
}

static IrFunc *modify_accessor(uint32_t k, bool here) {
    const Ty *ty = kinds[k].ty;
    IrFunc *f = declare(symbol('m', k, 'M'), accessor(SLOTS(SELF_MODIFY), ty, IR_INDIRECT_INOUT), here);
    if (!here) return f;
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrValue *at = field(b, b->params.items[0], kinds[k].offset, ty);
    IrInst *access = add(b, IR_BEGIN_ACCESS_OP, &at, 1);
    access->at.number = IR_ACCESS_MODIFY;
    if (k % 3 == 1) access->at.flags = IR_F_DYNAMIC;
    IrValue *scope = value(b, ty, true, access);
    branch(add(b, IR_YIELD_OP, &scope, 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        add(next[i], IR_END_ACCESS_OP, &scope, 1);
        IrValue *tag = number(next[i], word, i + 1);
        if (kinds[k].size) call(next[i], IR_APPLY_OP, seen, ARGS(at, tag));
        else call(next[i], IR_APPLY_OP, note, &tag, 1);
        end(next[i], i);
    }
    return f;
}

/* Lends a copy. Storage that is large or aligned to 64 bytes lasts as well, and some that is gone before. */
static void copy_accessor(uint32_t k) {
    const Ty *ty = kinds[k].ty;
    IrFunc *f = declare(symbol('t', k, 'M'), accessor(SLOTS(SELF_MODIFY), ty, IR_INDIRECT_INOUT), true);
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrValue *at = field(b, b->params.items[0], kinds[k].offset, ty);
    IrValue *first = local(b, k % 4 == 1 ? padding(20 * 1024, 16) : k % 4 == 2 ? padding(128, 64) : word), *copy = local(b, ty);
    if (k % 4 == 3) {
        IrValue *brief = local(b, padding(9000, 16));
        add(b, IR_DEALLOC_STACK_OP, &brief, 1);
    }
    move(b, at, copy);
    branch(add(b, IR_YIELD_OP, &copy, 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        move(next[i], copy, at);
        call(next[i], IR_APPLY_OP, note, ARGS(number(next[i], word, i + 1)));
        add(next[i], IR_DEALLOC_STACK_OP, &copy, 1);
        add(next[i], IR_DEALLOC_STACK_OP, &first, 1);
        end(next[i], i);
    }
}

static void nested_accessor(uint32_t k, IrFunc *inner) {
    const Ty *ty = kinds[k].ty;
    IrFunc *f = declare(symbol('n', k, 'M'), accessor(SLOTS(SELF_MODIFY), ty, IR_INDIRECT_INOUT), true);
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrInst *begin = call(b, IR_BEGIN_APPLY_OP, inner, ARGS(b->params.items[0]));
    IrValue *at = value(b, ty, true, begin), *open = value(b, token, false, begin);
    branch(add(b, IR_YIELD_OP, &at, 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        add(next[i], IR_END_APPLY_OP, &open, 1);     /* also on the unwind edge, as the stock compiler does */
        end(next[i], i);
    }
}

/* Two yields that go on at the same blocks, arguments in both banks and on the stack. */
static void subscript(const char *name) {
    IrSlotTy w = {.ty = word, .conv = IR_IN_TRIVIAL};
    IrFunc *f = declare(name, accessor(SLOTS(w, {.ty = real, .conv = IR_IN_TRIVIAL}, {.ty = bit, .conv = IR_IN_TRIVIAL},
                                             w, w, w, w, w, w, w, w, SELF_MODIFY), word, IR_INDIRECT_INOUT), true);
    IrBlock *b = f->blocks.items[0], *side[2] = {block(f), block(f)}, *next[2] = {block(f), block(f)};
    IrValue **in = b->params.items, *tags[2] = {number(b, word, 1), number(b, word, 2)};
    branch(add(b, IR_COND_BR_OP, &in[2], 1), side[0], side[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        value(next[i], word, true, NULL);
        value(next[i], word, false, NULL);
    }
    for (uint32_t i = 0; i < 2; ++i) {
        IrValue *at = field(side[i], in[11], i * 8, word);
        branch(add(side[i], IR_YIELD_OP, ARGS(at, at, tags[0], at, tags[1])), next[0], next[1], 1, 2);
    }
    for (uint32_t i = 0; i < 2; ++i) {
        call(next[i], IR_APPLY_OP, seen, next[i]->params.items, 2);
        call(next[i], IR_APPLY_OP, note, &in[0], 1);
        call(next[i], IR_APPLY_OP, note, &in[10], 1);
        call(next[i], IR_APPLY_OP, real_note, &in[1], 1);
        end(next[i], i);
    }
}

static IrFunc *view(const char *name, bool here) {
    return declare(name, accessor(SLOTS({.ty = kinds[4].ty, .conv = IR_IN_GUARANTEED}), word, IR_IN_TRIVIAL), here);
}
#define VIEW "$s1M2T4V4views5Int64Vvr"

/* Passes a copy of its argument on, and both have to last. */
static void deep_accessor(void) {
    IrFunc *f = view("$s1M2T4V4deeps5Int64Vvr", true);
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrInst *begin = call(b, IR_BEGIN_APPLY_OP, view(VIEW, false), b->params.items, 1);
    IrValue *lent = value(b, word, false, begin), *open = value(b, token, false, begin);
    branch(add(b, IR_YIELD_OP, &lent, 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        add(next[i], IR_END_APPLY_OP, &open, 1);
        end(next[i], i);
    }
}

static void probe_view(void) {
    IrSlotTy at = {.ty = kinds[4].ty, .conv = IR_INDIRECT_IN_GUARANTEED};
    IrFunc *f = declare("probe_view", plain(IR_REP_THIN, SLOTS(at, at)), true);
    IrFunc *take = declare("m_take", plain(IR_REP_THIN, SLOTS({.ty = kinds[4].ty, .conv = IR_IN_GUARANTEED})), false);
    IrBlock *b = f->blocks.items[0];
    IrValue *two[2];
    for (uint32_t i = 0; i < 2; ++i) two[i] = value(b, kinds[4].ty, false, add(b, IR_LOAD_BORROW_OP, &b->params.items[i], 1));
    IrInst *begin = call(b, IR_BEGIN_APPLY_OP, view(VIEW, false), two, 1);
    IrValue *lent = value(b, word, false, begin), *open = value(b, token, false, begin);
    call(b, IR_APPLY_OP, take, &two[1], 1);
    call(b, IR_APPLY_OP, note, &lent, 1);
    add(b, IR_END_APPLY_OP, &open, 1);
    end(b, false);
}

/* Lends storage and then stops, whatever the caller does: nothing behind the yield names the storage. */
static void doomed_accessor(void) {
    IrFunc *f = declare("doomed", accessor(SLOTS(SELF_MODIFY), word, IR_INDIRECT_INOUT), true);
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrValue *at = local(b, word);
    move(b, field(b, b->params.items[0], 0, word), at);
    branch(add(b, IR_YIELD_OP, &at, 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) add(next[i], IR_UNREACHABLE_OP, NULL, 0);
}

/* A type that is only known at run time: its metadata is needed again behind the yield. */
static IrFunc *kind;
static const GenSig *any;
static void say_kind(IrBlock *b, IrValue *x, uint32_t tag) {
    call(b, IR_APPLY_OP, kind, ARGS(x, number(b, word, tag)))->at.subs = ty_substs_identity(cx, any);
}

static IrFunc *lend_any(const char *name, bool here) {
    const Ty *t = ty_param(cx, 0, 0, false);
    IrSig sig = *accessor(SLOTS({.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED}, SELF_READ), t, IR_INDIRECT_IN_GUARANTEED);
    sig.generics = any;
    IrFunc *f = declare(name, fx_sig(cx, &sig), here);
    f->generics = any;
    if (!here) return f;
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    branch(add(b, IR_YIELD_OP, &b->params.items[0], 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        say_kind(next[i], b->params.items[0], i + 1);
        end(next[i], i);
    }
    return f;
}

static void probe_any(const char *name) {
    const Ty *t = ty_param(cx, 0, 0, false);
    IrSig sig = *plain(IR_REP_THIN, SLOTS({.ty = t, .conv = IR_INDIRECT_IN_GUARANTEED}, {.ty = byte, .conv = IR_INDIRECT_IN_GUARANTEED},
                                        {.ty = bit, .conv = IR_IN_TRIVIAL}));
    sig.generics = any;
    IrFunc *f = declare("probe_g", fx_sig(cx, &sig), true);
    f->generics = any;
    IrBlock *b = f->blocks.items[0], *next[2] = {block(f), block(f)};
    IrInst *begin = call(b, IR_BEGIN_APPLY_OP, lend_any(name, false), b->params.items, 2);
    begin->at.subs = ty_substs_identity(cx, any);
    IrValue *lent = value(b, t, true, begin), *open = value(b, token, false, begin);
    say_kind(b, lent, 7);
    branch(add(b, IR_COND_BR_OP, &b->params.items[2], 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        add(next[i], i ? IR_END_APPLY_OP : IR_ABORT_APPLY_OP, &open, 1);
        end(next[i], false);
    }
}

static void probes(uint32_t k) {
    const Ty *ty = kinds[k].ty;
    IrSlotTy other = {.ty = ty, .conv = IR_INDIRECT_INOUT};
    IrFunc *f = declare(one_printf(cx->arena, "probe_r%u", k), plain(IR_REP_THIN, SLOTS(SELF_READ, other)), true);
    IrBlock *b = f->blocks.items[0];
    IrInst *begin = call(b, IR_BEGIN_APPLY_OP, read_accessor(k, false), b->params.items, 1);
    IrValue *lent = value(b, ty, false, begin), *open = value(b, token, false, begin);
    add(b, IR_STORE_OP, ARGS(lent, b->params.items[1]))->at.flags = IR_F_TRIVIAL;
    add(b, IR_END_APPLY_OP, &open, 1);
    end(b, false);

    f = declare(one_printf(cx->arena, "probe_m%u", k),
                plain(IR_REP_THIN, SLOTS(SELF_MODIFY, other, {.ty = bit, .conv = IR_IN_TRIVIAL})), true);
    b = f->blocks.items[0];
    IrBlock *next[2] = {block(f), block(f)};
    begin = call(b, IR_BEGIN_APPLY_OP, modify_accessor(k, false), b->params.items, 1);
    lent = value(b, ty, true, begin);
    open = value(b, token, false, begin);
    move(b, b->params.items[1], lent);
    branch(add(b, IR_COND_BR_OP, &b->params.items[2], 1), next[0], next[1], 1, 0);
    for (uint32_t i = 0; i < 2; ++i) {
        add(next[i], i ? IR_END_APPLY_OP : IR_ABORT_APPLY_OP, &open, 1);
        end(next[i], false);
    }
}

static bool write_object(bool callee, const char *subscript_name, const char *generic_name, const char *path) {
    cx = one_test_cx("M");
    CgModule *cg = calloc(1, sizeof(*cg));
    CHECK(cx && cg);
    cg_mod_init(cg, "M");
    ir.cx = cx;
    const Ty *scalar[CODES];
    for (uint32_t i = 0; i < CODES; ++i)
        scalar[i] = codes[i].code == 'v' || codes[i].code == 'B'
            ? fx_type(cx, (Ty){.kind = TY_BUILTIN, .as.builtin = sv_from_cstr(codes[i].builtin)}, fx_fixed(codes[i].size, codes[i].size))
            : ty_builtin(cx, codes[i].builtin);
    word = scalar[0]; byte = scalar[3]; bit = scalar[4]; real = scalar[6]; token = ty_builtin(cx, "SILToken");
    for (uint32_t k = 0; k < kind_count; ++k) {
        const Ty *fields[FIELDS];
        uint32_t offsets[FIELDS], n = 0, at = 0;
        for (; kinds[k].fields[n]; ++n) {
            uint32_t c = code_of(kinds[k].fields[n]);
            fields[n] = scalar[c];
            offsets[n] = up(at, codes[c].size);
            at = offsets[n] + codes[c].size;
        }
        kinds[k].ty = fx_record(cx, fx_decl(cx, DCL_STRUCT, "T", 0, NULL), NULL, 0, fields, offsets, n, kinds[k].size, kinds[k].align);
    }
    IrSlotTy w = {.ty = word, .conv = IR_IN_TRIVIAL};
    note = declare("m_note", plain(IR_REP_THIN, &w, 1), false);
    real_note = declare("m_real", plain(IR_REP_THIN, SLOTS({.ty = real, .conv = IR_IN_TRIVIAL})), false);
    seen = declare("m_seen", plain(IR_REP_THIN, SLOTS(SELF_READ, w)), false);
    any = fx_gen(cx, &(GenSig){.params = &(GenParam){0}, .param_count = 1, .depth_counts = &(uint32_t){1}, .depth_count = 1});
    IrSig generic = *plain(IR_REP_THIN, SLOTS({.ty = ty_param(cx, 0, 0, false), .conv = IR_INDIRECT_IN_GUARANTEED}, w));
    generic.generics = any;
    kind = declare("m_kind", fx_sig(cx, &generic), false);
    if (callee) {
        lend_any(generic_name, true);
        deep_accessor();
        doomed_accessor();
    } else {
        probe_any(generic_name);
        probe_view();
    }
    for (uint32_t k = 0; k < kind_count; ++k) {
        if (!callee) {
            probes(k);
            continue;
        }
        read_accessor(k, true);
        nested_accessor(k, modify_accessor(k, true));
        copy_accessor(k);
    }
    if (callee) subscript(subscript_name);

    EmModule *em = em_module_new(cx, &ir, cg);
    bool ok = em != NULL;
    for (uint32_t n = 0; ok && n < ir.funcs.count; ++n) ok = em_function(em, ir.funcs.items[n]);
    ok = ok && em_finish(em) && !cx->refusals.count && cg_mod_write_obj(cg, path, CG_PLAT_MACOS);
    for (uint32_t n = 0; n < cx->refusals.count; ++n)
        fprintf(stderr, "%s %s\n", cx->refusals.items[n].place, cx->refusals.items[n].text);
    cg_mod_free(cg);
    free(cg);
    one_test_cx_free(cx);
    return ok;
}

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    make_kinds((uint32_t)atoi(argv[2]), (uint32_t)atoi(argv[3]));
    CHECK(kind_count && kind_count <= MAX_TYPES);
    if (!strcmp(argv[1], "lib")) write_library();
    else if (!strcmp(argv[1], "client")) write_client();
    else if (!strcmp(argv[1], "stock")) write_stock();
    else if (argc == 7) return write_object(!strcmp(argv[1], "callee"), argv[4], argv[5], argv[6]) ? 0 : 1;
    else return 2;
    return 0;
}

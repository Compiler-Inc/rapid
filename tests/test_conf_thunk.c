/*
 * test_conf_thunk.c - witness thunks and dispatch thunks against those of swiftc.
 *
 *   test_conf_thunk gen <count> <seed> <out.swift>
 *       writes a program with <count> protocols of random signatures, their conforming types and generic callers
 *   test_conf_thunk thunks <count> <seed> <in.s> <out.s> <out.o>
 *       reads swiftc's assembly of that program, removes the witness thunks from it and writes an object with ours
 *
 *   test_conf_thunk dispatch <count> <seed> <in.s> <out.o>
 *       writes the dispatch thunks of the protocols; the assembly is that of a module that evolves
 *
 * One round: gen t.swift; swiftc -emit-assembly t.swift -o t.s (with -Onone and with -O); thunks t.s u.s thunk.o; link t.s
 * alone and u.s with thunk.o; run both with the same argument (none, or the number of one test) and compare the output.
 * For dispatch use -enable-library-evolution, make the value types @frozen and compare the loads of the functions.
 *
 * The program linked with our object must print the same as the program that swiftc builds alone, and leak nothing.
 * Descriptions are built here by hand. With -DRT_STUBS the runtime type functions that conf_thunk.c needs are simple
 * versions in this file, which ask helpers in the Swift program for metadata. With -DREAL_LAYOUT layouts and names come
 * from rt_layout.c and rt_mangle.c.
 */
#include "../compiler/conf.h"
#include "../compiler/conf_abi.h"
#include "../compiler/rt_source.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Text and random numbers ---- */

typedef struct { char *at; size_t len, cap; } Text;

static void add(Text *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void add(Text *t, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    size_t n = (size_t)vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (t->len + n + 1 > t->cap) {
        t->cap = (t->len + n + 1) * 2;
        t->at = realloc(t->at, t->cap);
        if (!t->at) abort();
    }
    vsnprintf(t->at + t->len, n + 1, fmt, ap);
    t->len += n;
    va_end(ap);
}

static uint64_t gRandom;
static unsigned rnd(unsigned n) {
    gRandom ^= gRandom << 13;
    gRandom ^= gRandom >> 7;
    gRandom ^= gRandom << 17;
    return (unsigned)((gRandom >> 11) % n);
}

/* ---- Descriptions ---- */

static Arena gArena;
static RtEmit gE;
static RtDecl gModule;

static const char *text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static const char *text(const char *fmt, ...) {
    char b[4096];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof(b), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(b)) abort();
    return arena_copy_cstr(&gArena, b);
}

#define NEW(T) ARENA_ALLOC(&gArena, T)
#define NEWN(T, n) ARENA_ALLOC_N(&gArena, T, (n) ? (n) : 1)

static const RtType *nominal(const RtDecl *d, const RtType *a) { return rt_type_apply(&gE, d, &a, a ? 1 : 0); }
static const RtType *std(const char *name) { return rt_std_type(&gE, name); }
static const RtType *optional(const RtType *t) { return nominal(rt_std_decl(&gE, "Optional"), t); }

static const RtType *tuple(size_t n, const RtType *const *t) {
    RtType *r = NEW(RtType);
    RtElem *e = NEWN(RtElem, n);
    for (size_t i = 0; i < n; i++) e[i].type = t[i];
    r->kind = RT_TY_TUPLE;
    r->elems = e;
    r->nelems = n;
    return r;
}

static RtType *function(size_t n, RtElem *p, const RtType *result) {
    RtType *r = NEW(RtType);
    r->kind = RT_TY_FUNC;
    r->elems = p;
    r->nelems = n;
    r->result = result;
    r->escaping = true;
    return r;
}

static const RtType *existential(const RtDecl *p) {
    RtType *r = NEW(RtType);
    const RtDecl **l = NEW(const RtDecl *);
    l[0] = p;
    r->kind = RT_TY_EXISTENTIAL;
    r->protos = l;
    r->nprotos = p ? 1 : 0;
    return r;
}

static RtDecl *declare(RtDeclKind kind, const char *name, const RtDecl *parent) {
    RtDecl *d = NEW(RtDecl);
    d->kind = kind;
    d->name = name;
    d->parent = parent;
    d->access = RT_ACCESS_PUBLIC;
    return d;
}

/* ---- The pool of concrete types ----
 * Type k has the Swift functions mk<k>(Int) -> T, sh<k>(T) -> String and md<k>() for its metadata. */

typedef struct {
    const char *swift;
    const RtType *type;
    const char *make, *show;    /* expressions of `i` and `x` */
    bool simple;                /* may be inside an optional */
} Pool;

enum { MAX_POOL = 400 };        /* checked in pool() */
static Pool gPool[MAX_POOL];
static int gPools;
static Text gTypes;

static int pool(const char *swift, const RtType *t, bool simple, const char *make, const char *show) {
    for (int i = 0; i < gPools; i++) if (strcmp(gPool[i].swift, swift) == 0) return i;
    if (gPools == MAX_POOL) abort();
    gPool[gPools] = (Pool){ swift, t, make, show ? show : "\"\\(x)\"", simple };
    return gPools++;
}

static RtDecl *gBase;            /* a class that others inherit from */
static int gInt, gString, gObj, gAny, gFn, gErrI, gErrS, gErrB, gErrD, gErrN;

static RtDecl *make_struct(const char *name, int n, const int *of, Text *make) {
    RtDecl *d = declare(RT_DECL_STRUCT, name, &gModule);
    RtField *f = NEWN(RtField, n);
    add(make, "%s(", name);
    for (int i = 0; i < n; i++) {
        f[i].name = text("f%d", i);
        f[i].type = gPool[of[i]].type;
        f[i].is_var = true;
        add(make, "%sf%d: mk%d(i &+ %d)", i ? ", " : "", i, of[i], i + 1);
    }
    add(make, ")");
    d->fields = f;
    d->nfields = (size_t)n;
    return d;
}

static int add_struct(int n, const int *of, const char *extra) {
    const char *name = text("S%d", gPools);
    Text make = { 0 }, show = { 0 };
    RtDecl *d = make_struct(name, n, of, &make);
    add(&gTypes, "public struct %s%s {", name, extra);
    add(&show, "\"%s[", name);
    for (int i = 0; i < n; i++) {
        add(&gTypes, " public var f%d: %s;", i, gPool[of[i]].swift);
        add(&show, "\\(sh%d(x.f%d)) ", of[i], i);
    }
    add(&gTypes, " }\n");
    add(&show, "]\"");
    int k = pool(name, nominal(d, NULL), false, text("%s", make.at), text("%s", show.at));
    free(make.at);
    free(show.at);
    return k;
}

static int add_tuple(int n, const int *of) {
    Text name = { 0 }, make = { 0 }, show = { 0 };
    const RtType *t[8];
    add(&name, "(");
    add(&make, "(");
    add(&show, "\"");
    for (int i = 0; i < n; i++) {
        add(&name, "%s%s", i ? ", " : "", gPool[of[i]].swift);
        add(&make, "%smk%d(i &+ %d)", i ? ", " : "", of[i], i);
        add(&show, "\\(sh%d(x.%d));", of[i], i);
        t[i] = gPool[of[i]].type;
    }
    add(&name, ")");
    add(&make, ")");
    add(&show, "\"");
    int k = pool(text("%s", name.at), tuple((size_t)n, t), false, text("%s", make.at), text("%s", show.at));
    free(name.at); free(make.at); free(show.at);
    return k;
}

static void fill_pool(void) {
    static const char *const ints[] = { "Int", "Int8", "UInt8", "Int16", "UInt16", "Int32", "UInt32", "Int64" };
    for (size_t i = 0; i < sizeof(ints) / sizeof(ints[0]); i++)
        pool(ints[i], std(ints[i]), true, text("%s(truncatingIfNeeded: i &* 37)", ints[i]), NULL);
    gInt = 0;
    int flt = pool("Float", std("Float"), true, "Float(i) + 0.5", NULL);
    int dbl = pool("Double", std("Double"), true, "Double(i) + 0.25", NULL);
    int boolean = pool("Bool", std("Bool"), true, "i % 2 == 1", NULL);
    gString = pool("String", std("String"), true, "String(repeating: \"s\\(i)\", count: 9)", NULL);
    pool("[Int]", nominal(rt_std_decl(&gE, "Array"), std("Int")), true, "[i, i &+ 1, i &+ 2]", NULL);
    RtDecl *obj = declare(RT_DECL_CLASS, "Obj", &gModule);
    RtField *f = NEW(RtField);
    f->name = "v";
    f->type = std("Int");
    f->is_var = true;
    obj->fields = f;
    obj->nfields = 1;
    obj->is_final = true;
    add(&gTypes, "nonisolated(unsafe) public var alive = 0\npublic final class Obj { public var v: Int; "
                 "public init(_ v: Int) { self.v = v; alive += 1 }; deinit { alive -= 1 } }\n");
    gObj = pool("Obj", nominal(obj, NULL), true, "Obj(i)", "\"Obj\\(x.v)\"");
    gAny = pool("Any", existential(NULL), false, "(i % 2 == 0 ? mk11(i) as Any : i as Any)", NULL);
    for (int i = 0, n = gPools; i < n; i++) {
        if (!gPool[i].simple || i % 3 == 1) continue;
        pool(text("%s?", gPool[i].swift), optional(gPool[i].type), false,
             text("(i %% 4 == 3 ? nil : mk%d(i))", i), text("x == nil ? \"nil\" : sh%d(x!)", i));
    }
    RtElem *p = NEW(RtElem);
    p->type = std("Int");
    gFn = pool("(Int) -> Int", function(1, p, std("Int")), false, "({ let o = Obj(i); return { $0 &+ o.v } }())",
               "\"fn\\(x(3))\"");
    p = NEW(RtElem);
    p->type = std("String");
    pool("(String) -> Obj", function(1, p, gPool[gObj].type), false, "({ let o = Obj(i); return { Obj($0.count &+ o.v) } }())",
         "\"fn\\(x(\"abc\").v)\"");
    /* protocols, metatypes and references that do not own */
    add(&gTypes, "public protocol CB: AnyObject {}\nextension Obj: CB {}\npublic struct E0: Error { public var v: Int }\n"
                 "nonisolated(unsafe) public let kept = Obj(77)\n"
                 "public struct Weak { public weak var o: Obj?; public var i: Int8 }\npublic struct Unowned { public unowned var o: Obj; public var i: Int8 }\n"
                 "open class Base { public var q: Int = 3; public init() {}; public func qq() {} }\n");
    RtDecl *cb = declare(RT_DECL_PROTOCOL, "CB", &gModule);
    cb->class_bound = true;
    pool("any CB", existential(cb), false, "Obj(i)", "\"cb\\((x as! Obj).v)\"");
    RtType *ao = (RtType *)(uintptr_t)existential(NULL);
    ao->any_object = true;
    pool("AnyObject", ao, false, "Obj(i)", "\"ao\\((x as! Obj).v)\"");
    pool("any Error", existential(rt_std_decl(&gE, "Error")), false, "E0(v: i)", "\"e\\((x as! E0).v)\"");
    static const char *const metas[] = { "Obj.Type", "Int.Type", "Any.Type" };
    for (int i = 0; i < 3; i++) {
        RtType *mt = NEW(RtType);
        mt->kind = i == 2 ? RT_TY_EXIST_METATYPE : RT_TY_METATYPE;
        mt->result = gPool[i == 0 ? gObj : i == 1 ? gInt : gAny].type;
        pool(metas[i], mt, false, i == 0 ? "Obj.self" : i == 1 ? "Int.self" : "(i % 2 == 0 ? Int.self : String.self)", NULL);
    }
    RtDecl *held[2];
    for (int i = 0; i < 2; i++) {
        held[i] = declare(RT_DECL_STRUCT, i ? "Unowned" : "Weak", &gModule);
        RtField *hf = NEWN(RtField, 2);
        hf[0] = (RtField){ .name = "o", .type = i ? gPool[gObj].type : optional(gPool[gObj].type), .is_var = true, .ref = i ? RT_REF_UNOWNED : RT_REF_WEAK };
        hf[1] = (RtField){ .name = "i", .type = std("Int8"), .is_var = true };
        held[i]->fields = hf;
        held[i]->nfields = 2;
        pool(held[i]->name, nominal(held[i], NULL), false, text("%s(o: kept, i: Int8(truncatingIfNeeded: i))", held[i]->name),
             i ? "\"un\\(x.o.v)\\(x.i)\"" : "\"weak\\(x.o!.v)\\(x.i)\"");
    }
    gBase = declare(RT_DECL_CLASS, "Base", &gModule);
    RtField *bf = NEW(RtField);
    *bf = (RtField){ .name = "q", .type = std("Int"), .is_var = true };
    gBase->fields = bf;
    gBase->nfields = 1;
    RtMethod *bm = NEWN(RtMethod, 5);
    for (int i = 0; i < 5; i++) bm[i] = (RtMethod){ .kind = RT_M_METHOD, .descriptor = text("b%dTq", i), .instance = true };
    gBase->methods = bm;
    gBase->nmethods = 5;
    /* enums: a single case with a floating point part, and several payloads */
    RtDecl *one = declare(RT_DECL_ENUM, "One", &gModule);
    RtCase *cs = NEWN(RtCase, 1);
    cs[0].name = "a";
    cs[0].payload = tuple(2, (const RtType *[]){ std("Double"), std("Int8") });
    one->cases = cs;
    one->ncases = 1;
    add(&gTypes, "public enum One { case a(Double, Int8) }\npublic enum Two { case a(String), b, c(Int) }\n"
                 "public struct Void0 {}\n");
    pool("One", nominal(one, NULL), false, "One.a(Double(i), 7)", NULL);
    RtDecl *two = declare(RT_DECL_ENUM, "Two", &gModule);
    cs = NEWN(RtCase, 3);
    cs[0].name = "a"; cs[0].payload = std("String");
    cs[1].name = "b";
    cs[2].name = "c"; cs[2].payload = std("Int");
    two->cases = cs;
    two->ncases = 3;
    two->layout = (RtKnownLayout){ .known = true, .size = 17, .align = 8, .xi = 253, .bitwise_takable = true };
    pool("Two", nominal(two, NULL), false, "(i % 3 == 0 ? Two.a(mk11(i)) : i % 3 == 1 ? .b : .c(i))", NULL);
    pool("Void0", nominal(declare(RT_DECL_STRUCT, "Void0", &gModule), NULL), false, "Void0()", NULL);
    add_struct(2, (int[]){ flt, 1 }, "");
    add_struct(3, (int[]){ 1, 3, flt }, "");
    add_struct(4, (int[]){ dbl, flt, boolean, 5 }, "");
    for (int words = 1; words <= 6; words++) {
        int of[6];
        for (int i = 0; i < words; i++) of[i] = i % 2 ? gString - (int)rnd(3) : (int)rnd(8);
        add_struct(words, of, "");
    }
    add_struct(2, (int[]){ gAny, 1 }, "");
    add_struct(2, (int[]){ gFn, gObj }, "");
    for (int i = 0; i < 14; i++) {
        int of[6], n = 1 + (int)rnd(6);
        for (int k = 0; k < n; k++) of[k] = (int)rnd((unsigned)gPools);
        add_struct(n, of, "");
    }
    add_tuple(2, (int[]){ 1, 2 });
    add_tuple(2, (int[]){ gString, dbl });
    add_tuple(3, (int[]){ 1, gInt, gObj });
    add_tuple(2, (int[]){ gFn, gInt });
    for (int i = 0; i < 6; i++) add_tuple(2 + i % 3, (int[]){ (int)rnd((unsigned)gPools), (int)rnd((unsigned)gPools), (int)rnd(8), (int)rnd(12) });
    gErrI = add_struct(1, (int[]){ gInt }, ": Error");
    gErrS = add_struct(2, (int[]){ gString, 1 }, ": Error");
    gErrB = add_struct(5, (int[]){ gString, gString, gInt, dbl, gObj }, ": Error, @unchecked Sendable");
    gErrD = add_struct(1, (int[]){ dbl }, ": Error");
    /* An NSError must arrive as the object that was thrown, not in a box. */
    RtDecl *ns = declare(RT_DECL_CLASS, "NSError", &gModule), *own = declare(RT_DECL_CLASS, "ErrN", &gModule);
    ns->origin = RT_ORIGIN_OBJC;
    own->superclass = nominal(ns, NULL);
    own->is_final = true;
    add(&gTypes, "public final class ErrN: NSError, @unchecked Sendable { deinit { alive -= 1 } }\n");
    gErrN = pool("ErrN", nominal(own, NULL), false, "({ alive += 1; return ErrN(domain: \"d\", code: i) }())",
                 "\"\\(x.code) \\(type(of: x as any Error as NSError))\"");
}

static void write_pool(Text *o) {
    add(o, "%s", gTypes.at);
    for (int i = 0; i < gPools; i++) {
        add(o, "@inline(never) public func mk%d(_ i: Int) -> %s { %s }\n", i, gPool[i].swift, gPool[i].make);
        add(o, "@inline(never) public func sh%d(_ x: %s) -> String { %s }\n", i, gPool[i].swift, gPool[i].show);
        add(o, "@_cdecl(\"md%d\") public func md%d() -> UnsafeRawPointer { unsafeBitCast((%s).self as Any.Type, "
               "to: UnsafeRawPointer.self) }\n", i, i, gPool[i].swift);
    }
    int errors[] = { gErrI, gErrS, gErrB, gErrD, gErrN };
    for (int i = 0; i < 5; i++)
        add(o, "@_cdecl(\"wt%d\") public func wt%d() -> UnsafeRawPointer { unsafeBitCast(%s.self as any Error.Type, "
               "to: (UnsafeRawPointer, UnsafeRawPointer).self).1 }\n", errors[i], errors[i], gPool[errors[i]].swift);
}

/* ---- One test: a protocol with one requirement ---- */

typedef enum { K_METHOD = 0, K_MUTATING, K_STATIC, K_COMPUTED, K_SUBSCRIPT, K_STORED, K_INIT, K_VTABLE, K_DEFAULT,
               K_CASE, K_KINDS } Kind;

typedef struct {
    Kind kind;
    char owner;                 /* s struct, c final class, o open class, e enum, g generic struct, r generic class */
    ConfProtocol proto;
    ConfConformance conf;
    ConfRequirement *reqs;
    ConfWitness *wits;
    const char **suffix;        /* of the thunk, for each requirement */
    const char **callee;        /* of the function, or NULL */
    const char *cname;          /* the type that has the functions */
} Test;

static const RtType *param_type(unsigned depth, unsigned index) { return rt_type_param(&gE, depth, index); }

static const RtType *assoc(const RtDecl *p, const char *name) {
    RtType *t = NEW(RtType);
    t->kind = RT_TY_ASSOC;
    t->result = param_type(0, 0);
    t->proto = p;
    t->name = name;
    return t;
}

/* A type as the requirement and as the witness write it. */
typedef struct {
    const RtType *req, *wit;
    const char *sreq, *swit;
    int k;                      /* the concrete type */
    bool is_fn, escaping;       /* a function (A, k1) -> B or an optional of it */
    bool opt;
    int fa, fk, fr;             /* its parameters and result */
    bool is_self;               /* Self, or an optional of it with `opt` */
} Ref;

typedef struct { int a, b; const RtDecl *proto; const RtType *self; } Bind;

static Ref concrete(int k) {
    return (Ref){ .req = gPool[k].type, .wit = gPool[k].type, .sreq = gPool[k].swift, .swit = gPool[k].swift, .k = k };
}

static Ref associated(const Bind *b, bool second) {
    int k = second ? b->b : b->a;
    return (Ref){ .req = assoc(b->proto, second ? "B" : "A"), .wit = gPool[k].type, .sreq = second ? "B" : "A",
                  .swit = gPool[k].swift, .k = k };
}

static Ref pick(const Bind *b) {
    unsigned r = rnd(10);
    return r < 2 ? associated(b, false) : r < 4 ? associated(b, true) : concrete((int)rnd((unsigned)gPools - 5u));
}

static const char *escaping_arg(int k) { return gPool[k].type->kind == RT_TY_FUNC ? "@escaping " : ""; }

static Ref function_ref(const Bind *b, bool parameter) {
    Ref a = associated(b, rnd(2)), k = concrete((int)rnd((unsigned)gPools - 5u)), r = rnd(3) ? associated(b, rnd(2)) : pick(b);
    Ref out = { .is_fn = true, .escaping = !parameter || rnd(2), .opt = parameter && rnd(4) == 0, .fa = a.k, .fk = k.k, .fr = r.k };
    if (out.opt) out.escaping = true;
    RtElem *p = NEWN(RtElem, 2), *q = NEWN(RtElem, 2);
    p[0].type = a.req; p[1].type = k.req;
    q[0].type = a.wit; q[1].type = k.wit;
    RtType *x = function(2, p, r.req), *y = function(2, q, r.wit);
    x->escaping = y->escaping = out.escaping;
    out.req = out.opt ? optional(x) : x;
    out.wit = out.opt ? optional(y) : y;
    const char *at = parameter && out.escaping && !out.opt ? "@escaping " : "";
    const char *f = out.opt ? "%s((%s%s, %s%s) -> %s)?" : "%s(%s%s, %s%s) -> %s";
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wformat-nonliteral"
    char s[2048];
    snprintf(s, sizeof(s), f, at, "", a.sreq, escaping_arg(k.k), k.sreq, r.sreq);
    out.sreq = text("%s", s);
    snprintf(s, sizeof(s), f, at, escaping_arg(a.k), a.swit, escaping_arg(k.k), k.swit, r.swit);
    out.swit = text("%s", s);
#pragma clang diagnostic pop
    return out;
}

static int gIndex;              /* of the test that is being built */
static bool gInCaller;          /* the text is for the generic caller, not for the witness */

static Ref self_ref(const Bind *b, const char *name, bool opt) {
    const RtType *s = param_type(0, 0);
    return (Ref){ .req = opt ? optional(s) : s, .wit = opt ? optional(b->self) : b->self, .opt = opt, .is_self = true,
                  .sreq = opt ? "Self?" : "Self", .swit = opt ? text("%s?", name) : name };
}

/* Swift that shows the value `x`. */
static const char *show(const Ref *r, const char *x) {
    if (r->is_self) {
        if (r->opt) return gInCaller ? text("(%s.map(d) ?? \"none\")", x) : text("(%s?.text%03d() ?? \"none\")", x, gIndex);
        return gInCaller ? text("d(%s)", x) : text("%s.text%03d()", x, gIndex);
    }
    if (!r->is_fn) return text("sh%d(%s)", r->k, x);
    if (r->opt) return text("(%s == nil ? \"nil\" : sh%d(%s!(mk%d(5), mk%d(6))))", x, r->fr, x, r->fa, r->fk);
    return text("sh%d(%s(mk%d(5), mk%d(6)))", r->fr, x, r->fa, r->fk);
}

/* Swift that makes a value. */
static const char *make(const Ref *r, int i) {
    if (r->is_self) return r->opt && i % 3 == 0 ? "nil" : gInCaller ? "x" : "self";
    if (!r->is_fn) return text("mk%d(%d)", r->k, i);
    if (r->opt && i % 3 == 0) return "nil";
    return text("{ [o = Obj(%d)] a, b in out(\"  in \\(o.v) \" + sh%d(a) + sh%d(b)); return mk%d(%d) }", i, r->fa, r->fk, r->fr, i + 1);
}

typedef struct {
    Ref type;
    RtOwnership req, wit;
    bool variadic;
} Param;

static RtElem element(const RtType *t, RtOwnership o) { return (RtElem){ .type = t, .ownership = o }; }

static const char *own_text(RtOwnership o) {
    return o == RT_OWN_INOUT ? "inout " : o == RT_OWN_OWNED ? "__owned " : o == RT_OWN_SHARED ? "__shared " : "";
}

/* "(_ p0: T, _ p1: U)" for the requirement or the witness. */
static void write_params(Text *o, const Param *p, int n, bool witness) {
    add(o, "(");
    for (int i = 0; i < n; i++) {
        const char *esc = !p[i].type.is_fn && (witness ? p[i].type.wit : p[i].type.req)->kind == RT_TY_FUNC &&
                          p[i].wit != RT_OWN_INOUT ? "@escaping " : "";
        add(o, "%s_ p%d: %s%s%s%s", i ? ", " : "", i, own_text(witness ? p[i].wit : p[i].req), p[i].variadic ? "" : esc,
            witness ? p[i].type.swit : p[i].type.sreq, p[i].variadic ? "..." : "");
    }
    add(o, ")");
}

static const RtGenericSig *protocol_sig(const RtDecl *p) {
    RtGenericSig *s = NEW(RtGenericSig);
    unsigned *per = NEW(unsigned);
    RtRequirement *r = NEW(RtRequirement);
    *per = 1;
    r->kind = RT_REQ_CONFORMS;
    r->subject = param_type(0, 0);
    r->proto = p;
    *s = (RtGenericSig){ .params_per_depth = per, .ndepths = 1, .reqs = r, .nreqs = 1 };
    return s;
}

static const char *show_param(const Param *p, const char *x) {
    return p->variadic ? text("%s.map { %s }.joined(separator: \",\")", x, show(&p->type, "$0")) : show(&p->type, x);
}

static void add_member(Test *t, RtMethodKind kind, const RtDecl *req, const char *suffix, ConfWitness w, const char *callee) {
    size_t n = t->proto.nmembers++;
    t->reqs[n] = (ConfRequirement){ .kind = kind, .member = req };
    t->wits[n] = w;
    t->suffix[n] = suffix;
    t->callee[n] = callee;
}

/* `u: U` in front of the parameters. */
static RtElem *one_more(int n, const RtElem *p, const RtType *first) {
    RtElem *q = NEWN(RtElem, n + 1);
    q[0].type = first;
    memcpy(q + 1, p, (size_t)n * sizeof(*q));
    return q;
}

/* The signature with one more depth: <U: Hashable>. */
static RtGenericSig with_own(RtGenericSig s) {
    unsigned *per = NEWN(unsigned, 2);
    RtRequirement *r = NEWN(RtRequirement, s.nreqs + 1);
    for (size_t i = 0; i < s.ndepths; i++) per[i] = s.params_per_depth[i];
    if (s.nreqs) memcpy(r, s.reqs, s.nreqs * sizeof(*r));
    per[s.ndepths] = 1;
    r[s.nreqs] = (RtRequirement){ .kind = RT_REQ_CONFORMS, .subject = param_type((unsigned)s.ndepths, 0), .proto = rt_std_decl(&gE, "Hashable") };
    return (RtGenericSig){ .params_per_depth = per, .ndepths = s.ndepths + 1, .reqs = r, .nreqs = s.nreqs + 1 };
}

/* `s` with the name `from` written as `to`. */
static const char *named(const char *s, const char *from, const char *to) {
    Text o = { 0 };
    size_t l = strlen(from);
    add(&o, "%s", "");
    while (*s) {
        if (strncmp(s, from, l) == 0) { add(&o, "%s", to); s += l; }
        else add(&o, "%c", *s++);
    }
    return o.at;
}

/* Builds test `n`: its descriptions, and its Swift code in `o`, the calls in `run`. */
static void build(Test *t, int n, Text *o, Text *run) {
    memset(t, 0, sizeof(*t));
    gIndex = n;
    gInCaller = false;
    t->kind = (Kind)(n % K_KINDS);
    static const char owners[] = "ssscegrooR";
    t->owner = t->kind == K_VTABLE ? (rnd(3) ? 'o' : 'R') : t->kind == K_CASE ? 'e' : owners[rnd(7)];
    if (t->kind == K_STORED && t->owner == 'e') t->owner = 's';
    if (t->kind == K_INIT && (strchr("ergR", t->owner))) t->owner = "sco"[rnd(3)];
    if (t->kind == K_DEFAULT && t->owner == 'r') t->owner = 'c';
    if (t->kind == K_DEFAULT && t->owner == 'R') t->owner = 'o';
    bool is_class = strchr("corR", t->owner) != NULL, generic = strchr("grR", t->owner) != NULL;
    bool opened = t->owner == 'o' || t->owner == 'R';
    bool based = is_class && rnd(3) == 0;       /* it has a superclass */
    /* the type conforms only if its parameter is Hashable */
    bool cond = generic && !opened && t->kind != K_STORED && rnd(3) == 0;
    /* the member is generic itself */
    bool gm = (t->kind == K_METHOD || t->kind == K_MUTATING || t->kind == K_STATIC || t->kind == K_VTABLE) && rnd(4) == 0;
    t->reqs = NEWN(ConfRequirement, 4);
    t->wits = NEWN(ConfWitness, 4);
    t->suffix = NEWN(const char *, 4);
    t->callee = NEWN(const char *, 4);
    const char *pname = text("P%03d", n), *cname = text("C%03d", n), *m = text("m%03d", n);
    t->cname = cname;

    RtDecl *p = declare(RT_DECL_PROTOCOL, pname, &gModule);
    const RtGenericSig *self_sig = protocol_sig(p);
    p->assoc_names = NEWN(const char *, 2);
    p->nassoc = 2;
    Bind b = { .a = (int)rnd((unsigned)gPools - 5u), .b = (int)rnd((unsigned)gPools - 5u), .proto = p };
    /* what the protocol says about its associated types */
    RtRequirement *more = NEWN(RtRequirement, 2);
    const char *a_says = "", *p_says = "";
    size_t nmore = 0;
    if (is_class && t->kind != K_MUTATING && rnd(3) == 0) { p->class_bound = true; p_says = ": AnyObject"; }
    if (rnd(4) == 0) {
        b.a = gObj;
        more[nmore++] = (RtRequirement){ .kind = RT_REQ_ANY_OBJECT, .subject = assoc(p, "A") };
        a_says = ": AnyObject";
    } else if (rnd(8) == 0) {
        more[nmore++] = (RtRequirement){ .kind = RT_REQ_SAME_TYPE, .subject = assoc(p, "A"), .type = gPool[b.a].type };
        a_says = text(" where A == %s", gPool[b.a].swift);
    }
    t->proto.reqs = more;
    t->proto.nreqs = nmore;
    p->sig = (RtGenericSig){ .reqs = more, .nreqs = nmore };

    /* the conforming type */
    int of[6], words = t->owner == 'e' ? 1 : 1 + (int)rnd(6);
    for (int i = 0; i < words; i++) of[i] = (int)rnd((unsigned)gPools - 5u);
    if (t->kind == K_STORED) of[rnd((unsigned)words)] = b.a;
    Text mk = { 0 }, fields = { 0 }, sh = { 0 };
    RtDecl *c = NULL;
    const RtType *gparam = NULL, *garg = NULL;
    int garg_k = (int)rnd(cond ? 12u : (unsigned)gPools - 5u);
    if (t->owner == 'e') {
        c = declare(RT_DECL_ENUM, cname, &gModule);
    } else {
        c = make_struct(cname, words, of, &mk);
        c->kind = is_class ? RT_DECL_CLASS : RT_DECL_STRUCT;
    }
    c->is_final = !opened;
    if (based) c->superclass = nominal(gBase, NULL);
    if (generic) {
        unsigned *per = NEW(unsigned);
        *per = 1;
        c->sig = (RtGenericSig){ .params_per_depth = per, .ndepths = 1, .reqs = NULL, .nreqs = 0 };
        gparam = param_type(0, 0);
        garg = gPool[garg_k].type;
        RtField *f = NEWN(RtField, words + 1);
        memcpy(f, c->fields, (size_t)words * sizeof(*f));
        f[words].name = "g";
        f[words].is_var = true;
        f[words].type = nominal(rt_std_decl(&gE, "Array"), gparam);
        c->fields = f;
        c->nfields++;
        mk.at[--mk.len] = 0;
        add(&mk, ", g: [mk%d(1)])", garg_k);
    }
    const RtType *ctype = nominal(c, gparam);
    const char *cswift = generic ? text("%s<%s>", cname, gPool[garg_k].swift) : cname;
    b.self = ctype;
    (void)garg;
    add(&sh, "\"%s", cname);
    for (int i = 0; i < words && t->owner != 'e'; i++) {
        add(&fields, "  public var f%d: %s\n", i, gPool[of[i]].swift);
        add(&sh, " \\(sh%d(x.f%d))", of[i], i);
    }
    if (generic) { add(&fields, "  public var g: [T]\n"); add(&sh, " \\(sh%d(x.g[0]))", garg_k); }

    /* parameters */
    bool accessor = t->kind == K_COMPUTED || t->kind == K_STORED;
    int np = accessor ? 0 : t->kind == K_SUBSCRIPT ? 1 + (int)rnd(3) : (int)rnd(rnd(3) ? 5 : 13);
    if (t->kind == K_CASE) np = (int)rnd(4);
    Param ps[16];
    for (int i = 0; i < np; i++) {
        bool plain = t->kind == K_SUBSCRIPT || t->kind == K_CASE;
        ps[i] = (Param){ .type = !plain && rnd(6) == 0 ? function_ref(&b, true) : pick(&b) };
        bool calls = t->kind == K_METHOD || t->kind == K_MUTATING || t->kind == K_VTABLE || t->kind == K_DEFAULT || t->kind == K_STATIC;
        if (calls && rnd(8) == 0) ps[i].type = self_ref(&b, cname, rnd(3) == 0);
        if (calls && i == np - 1 && !ps[i].type.is_fn && !(ps[i].type.wit->kind == RT_TY_FUNC) && rnd(4) == 0 &&
            !(ps[i].type.is_self && opened)) { ps[i].variadic = true; continue; }
        if (ps[i].type.is_self && opened) continue;
        if (plain || ps[i].type.is_fn || t->kind == K_INIT) continue;
        if (ps[i].type.is_self && t->kind == K_STATIC) continue;
        unsigned r = rnd(12);
        if (r == 0) ps[i].req = ps[i].wit = RT_OWN_INOUT;
        if (r == 1) ps[i].req = RT_OWN_OWNED;
        if (r == 2) ps[i].wit = RT_OWN_OWNED;
        if (r == 3) ps[i].req = ps[i].wit = RT_OWN_OWNED;
    }
    RtElem *rp = NEWN(RtElem, np), *wp = NEWN(RtElem, np);
    for (int i = 0; i < np; i++) {
        rp[i] = element(ps[i].type.req, ps[i].req);
        wp[i] = element(ps[i].type.wit, ps[i].wit);
        rp[i].variadic = wp[i].variadic = ps[i].variadic;
    }

    /* result and effects */
    Ref res = rnd(5) == 0 && !accessor && t->kind != K_SUBSCRIPT ? function_ref(&b, false) : pick(&b);
    if (t->kind == K_STORED) res = associated(&b, false);
    if ((t->kind == K_METHOD || t->kind == K_MUTATING) && !opened && rnd(5) == 0) res = self_ref(&b, cname, rnd(2));
    bool is_void = !accessor && t->kind != K_SUBSCRIPT && rnd(6) == 0;
    bool pair = !is_void && !res.is_fn && !accessor && t->kind != K_SUBSCRIPT && rnd(4) == 0;
    Ref second = pick(&b);
    const RtType *rr = is_void ? tuple(0, NULL) : pair ? tuple(2, (const RtType *[]){ res.req, second.req }) : res.req;
    const RtType *rw = is_void ? tuple(0, NULL) : pair ? tuple(2, (const RtType *[]){ res.wit, second.wit }) : res.wit;
    const char *srr = is_void ? "Void" : pair ? text("(%s, %s)", res.sreq, second.sreq) : res.sreq;
    const char *srw = is_void ? "Void" : pair ? text("(%s, %s)", res.swit, second.swit) : res.swit;
    const char *mkr = is_void ? "()" : pair ? text("(%s, %s)", make(&res, 3), make(&second, 4)) : make(&res, 3);
    int err = accessor || t->kind == K_SUBSCRIPT || t->kind == K_CASE || t->kind == K_INIT || t->kind == K_DEFAULT ? 0 : (int)rnd(8);
    int ek = (int[]){ gErrI, gErrS, gErrB, gErrD, gErrN }[rnd(5)];
    /* 1 throws/throws, 2 throws/nothing, 3 throws/typed, 4 typed/typed; else nothing */
    const char *er = err >= 1 && err <= 3 ? " throws" : err == 4 ? text(" throws(%s)", gPool[ek].swift) : "";
    const char *ew = err == 1 ? " throws" : err == 3 || err == 4 ? text(" throws(%s)", gPool[ek].swift) : "";
    bool throws = *ew != 0;

    if (gm) { rp = one_more(np, rp, param_type(1, 0)); wp = one_more(np, wp, param_type(generic, 0)); }
    RtType *fr = function((size_t)(np + gm), rp, rr), *fw = function((size_t)(np + gm), wp, rw);
    fr->throws = *er != 0;
    fw->throws = *ew != 0;
    if (err == 4) fr->error = gPool[ek].type;
    if (err == 3 || err == 4) fw->error = gPool[ek].type;

    Text preq = { 0 }, pwit = { 0 }, body = { 0 };
    write_params(&preq, ps, np, false);
    write_params(&pwit, ps, np, true);
    add(&body, "out(\"%s\"%s);", m, t->kind == K_STATIC || t->kind == K_INIT ? "" : text(" + self.text%03d()", n));
    for (int i = 0; i < np; i++) add(&body, " out(\" p%d=\" + %s);", i, show_param(&ps[i], text("p%d", i)));
    for (int i = 0; i < np; i++) if (ps[i].wit == RT_OWN_INOUT) add(&body, " p%d = %s;", i, make(&ps[i].type, 9));
    if (gm) {
        Text x = { 0 }, y = { 0 };
        add(&x, "<U: Hashable>(_ u: U%s%s", np ? ", " : "", preq.at + 1);
        add(&y, "<U: Hashable>(_ u: U%s%s", np ? ", " : "", pwit.at + 1);
        preq = x;
        pwit = y;
        add(&body, " out(\" u=\\(u)\");");
    }
    if (throws) add(&body, " if failNow { throw mk%d(7) };", ek);

    /* the declarations and what they mean */
    const char *header = generic ? text("%s<T>", cname) : cname;
    const char *kw = t->owner == 'e' ? "enum" : opened ? "class" : is_class ? "final class" : "struct";
    Text pt = { 0 }, ct = { 0 }, call = { 0 };
    add(&pt, "public protocol %s%s { associatedtype A%s; associatedtype B\n", pname, p_says, a_says);
    const char *aliases = text("  public typealias A = %s; public typealias B = %s\n", gPool[b.a].swift, gPool[b.b].swift);
    if (cond) add(&ct, "public %s %s%s {\n%s", kw, header, based ? ": Base" : "", fields.at);
    else add(&ct, "public %s %s: %s%s {\n%s%s", kw, header, based ? "Base, " : "", pname, aliases, fields.at ? fields.at : "");
    if (is_class || t->kind == K_INIT) {
        add(&ct, "  public init(");
        for (int i = 0; i < words; i++) add(&ct, "%sf%d: %s%s", i ? ", " : "", i, escaping_arg(of[i]), gPool[of[i]].swift);
        add(&ct, "%s) {", generic ? ", g: [T]" : "");
        for (int i = 0; i < words; i++) add(&ct, " self.f%d = f%d;", i, i);
        add(&ct, "%s%s", generic ? " self.g = g;" : "", is_class ? " alive += 1 }\n  deinit { alive -= 1 }\n" : " }\n");
    }
    if (cond) add(&ct, "}\nextension %s: %s where T: Hashable {\n%s", cname, pname, aliases);
    if (t->owner == 'e' && t->kind != K_CASE) {
        RtCase *cs = NEWN(RtCase, 2);
        cs[0].name = "x"; cs[0].payload = gPool[gString].type;
        cs[1].name = "y"; cs[1].payload = std("Int");
        c->cases = cs;
        c->ncases = 2;
        c->layout = (RtKnownLayout){ .known = true, .size = 17, .align = 8, .xi = 253, .bitwise_takable = true };
        add(&ct, "  case x(String), y(Int)\n");
        add(&mk, "%s.x(mk%d(2))", cname, gString);
        sh.len = 0;
        add(&sh, "\"\\(x)");
    }
    add(&sh, "\"");

    const RtDecl *context = c;
    RtRequirement *hashable = NEW(RtRequirement);
    RtGenericSig csig = c->sig;
    if (cond) {
        hashable[0] = (RtRequirement){ .kind = RT_REQ_CONFORMS, .subject = gparam, .proto = rt_std_decl(&gE, "Hashable") };
        csig.reqs = hashable;
        csig.nreqs = 1;
        RtDecl *ext = declare(RT_DECL_EXTENSION, "", &gModule);
        ext->extended = c;
        ext->sig = csig;
        context = ext;
    }
    RtDecl *req = declare(RT_DECL_FUNC, m, p), *wit = declare(RT_DECL_FUNC, m, context);
    req->sig = *self_sig;
    wit->sig = csig;
    req->type = fr;
    wit->type = fw;
    ConfWitness w = { .kind = CONF_W_FUNCTION, .member = wit };
    if (generic) {
        const RtType **s = NEW(const RtType *);
        s[0] = gparam;
        w.subst = s;
        w.nsubst = 1;
    }
    if (gm) {
        req->sig = with_own(*self_sig);
        wit->sig = with_own(csig);
        const RtType **s = NEWN(const RtType *, 2);
        s[0] = generic ? gparam : param_type(0, 0);
        s[1] = param_type(1, 0);
        w.subst = s;
        w.nsubst = generic ? 2 : 1;
    }
    const char *mut = "", *tries = *er ? "try " : "";
    const ConfWitness w0 = w;
    int stored_at = 0;
    switch (t->kind) {
    case K_MUTATING:
        if (!is_class) { mut = "mutating "; wit->is_mutating = true; }
        req->is_mutating = true;
        add(&pt, "  mutating func %s%s%s -> %s\n", m, preq.at, er, srr);
        add(&ct, "  @inline(never) public %sfunc %s%s%s -> %s { %s return %s }\n", mut, m, pwit.at, ew, srw, body.at, mkr);
        add_member(t, RT_M_METHOD, req, "FTW", w, "F");
        break;
    case K_METHOD:
        add(&pt, "  func %s%s%s -> %s\n", m, preq.at, er, srr);
        add(&ct, "  @inline(never) public func %s%s%s -> %s { %s return %s }\n", m, pwit.at, ew, srw, body.at, mkr);
        add_member(t, RT_M_METHOD, req, "FTW", w, "F");
        break;
    case K_STATIC:
        req->is_static = wit->is_static = true;
        add(&pt, "  static func %s%s%s -> %s\n", m, preq.at, er, srr);
        add(&ct, "  @inline(never) public %s func %s%s%s -> %s { %s return %s }\n", opened ? "class" : "static", m, pwit.at, ew, srw, body.at, mkr);
        add_member(t, RT_M_METHOD, req, "FZTW", w, "FZ");
        break;
    case K_VTABLE:
        add(&pt, "  func %s%s%s -> %s\n", m, preq.at, er, srr);
        add(&ct, "  public func %s%s%s -> %s { %s return %s }\n", m, pwit.at, ew, srw, body.at, mkr);
        add_member(t, RT_M_METHOD, req, "FTW", w, "F");
        break;
    case K_COMPUTED:
    case K_SUBSCRIPT: {
        bool sub = t->kind == K_SUBSCRIPT;
        if (sub) {
            req->kind = wit->kind = RT_DECL_SUBSCRIPT;
            add(&pt, "  subscript%s -> %s { get set }\n", preq.at, srr);
            add(&ct, "  public subscript%s -> %s { @inline(never) get { %s return %s } @inline(never) set { %s out(\" new=\" + %s) } }\n",
                pwit.at, srw, body.at, mkr, body.at, show(&res, "newValue"));
        } else {
            req->kind = wit->kind = RT_DECL_VAR;
            req->type = res.req;
            wit->type = res.wit;
            add(&pt, "  var %s: %s { get set }\n", m, srr);
            add(&ct, "  public var %s: %s { @inline(never) get { %s return %s } @inline(never) set { %s out(\" new=\" + %s) } }\n",
                m, srw, body.at, mkr, body.at, show(&res, "newValue"));
        }
        add_member(t, RT_M_GETTER, req, sub ? "cigTW" : "vgTW", w, sub ? "cig" : "vg");
        add_member(t, RT_M_SETTER, req, sub ? "cisTW" : "vsTW", w, sub ? "cis" : "vs");
        add_member(t, RT_M_MODIFY, req, sub ? "ciMTW" : "vMTW", w, sub ? "ciM" : "vM");
        break;
    }
    case K_STORED: {
        int at = 0;
        while (of[at] != b.a) at++;
        RtField *f = (RtField *)(uintptr_t)&c->fields[at];
        f->name = m;
        char from[16];
        snprintf(from, sizeof(from), "f%d", at);
        /* rename the field everywhere it was written */
        for (Text *x = &ct; x; x = x == &ct ? &mk : x == &mk ? &sh : NULL) {
            Text y = { 0 };
            for (size_t i = 0; i < x->len;) {
                size_t l = strlen(from);
                if (strncmp(x->at + i, from, l) == 0 && !isalnum((unsigned char)x->at[i + l]) &&
                    (i == 0 || !isalnum((unsigned char)x->at[i - 1]))) { add(&y, "%s", m); i += l; }
                else add(&y, "%c", x->at[i++]);
            }
            *x = y;
        }
        req->kind = RT_DECL_VAR;
        req->type = res.req;
        add(&pt, "  var %s: %s { get set }\n", m, srr);
        w = (ConfWitness){ .kind = CONF_W_STORED, .field = f };
        stored_at = at;
        if (opened) { w = (ConfWitness){ .kind = CONF_W_FUNCTION, .member = wit, .subst = w0.subst, .nsubst = w0.nsubst }; wit->kind = RT_DECL_VAR; wit->type = res.wit; }
        add_member(t, RT_M_GETTER, req, "vgTW", w, NULL);
        add_member(t, RT_M_SETTER, req, "vsTW", w, NULL);
        add_member(t, RT_M_MODIFY, req, "vMTW", w, NULL);
        break;
    }
    case K_INIT: {
        bool opt = rnd(2), wopt = opt && rnd(2);
        fr->result = opt ? optional(param_type(0, 0)) : param_type(0, 0);
        fw->result = wopt ? optional(ctype) : ctype;
        add(&pt, "  init%s(%s: Int%s%s\n", opt ? "?" : "", m, np ? ", " : "", preq.at + 1);
        add(&ct, "  @inline(never) public %sinit%s(%s: Int%s%s { %s alive += %d;", opened ? "required " : "", wopt ? "?" : "", m, np ? ", " : "", pwit.at + 1,
            body.at, is_class);
        for (int i = 0; i < words; i++) add(&ct, " f%d = mk%d(%d);", i, of[i], i);
        if (wopt) add(&ct, " if failNow { return nil }");
        add(&ct, " }\n");
        RtElem *q = NEWN(RtElem, np + 1), *z = NEWN(RtElem, np + 1);
        q[0].type = z[0].type = std("Int");
        memcpy(q + 1, rp, (size_t)np * sizeof(*q));
        memcpy(z + 1, wp, (size_t)np * sizeof(*z));
        fr->elems = q;
        fw->elems = z;
        fr->nelems = fw->nelems = (size_t)np + 1;
        add_member(t, RT_M_INIT, req, "fCTW", w, "fC");
        break;
    }
    case K_DEFAULT: {
        /* a generic method that an extension implements */
        RtDecl *ext = declare(RT_DECL_EXTENSION, "", &gModule);
        ext->extended = p;
        ext->sig = *self_sig;
        wit->parent = ext;
        unsigned *per = NEWN(unsigned, 2);
        per[0] = per[1] = 1;
        RtRequirement *rq = NEWN(RtRequirement, 2);
        rq[0] = self_sig->reqs[0];
        rq[1].kind = RT_REQ_CONFORMS;
        rq[1].subject = param_type(1, 0);
        rq[1].proto = rt_std_decl(&gE, "Hashable");
        req->sig = wit->sig = (RtGenericSig){ .params_per_depth = per, .ndepths = 2, .reqs = rq, .nreqs = 2 };
        /* the default sees the requirement's own types */
        for (int i = 0; i < np; i++) { wp[i] = rp[i]; wp[i].ownership = ps[i].wit; }
        RtElem *q = NEWN(RtElem, np + 1), *z = NEWN(RtElem, np + 1);
        q[0].type = z[0].type = param_type(1, 0);
        memcpy(q + 1, rp, (size_t)np * sizeof(*q));
        memcpy(z + 1, wp, (size_t)np * sizeof(*z));
        const RtType *full = tuple(2, (const RtType *[]){ rr, param_type(1, 0) });
        *fr = *function((size_t)np + 1, q, full);
        *fw = *function((size_t)np + 1, z, full);
        const RtType **s = NEWN(const RtType *, 2);
        s[0] = ctype;
        s[1] = param_type(generic ? 1 : 0, 0);
        w.subst = s;
        w.nsubst = 2;
        w.member = wit;
        add(&pt, "  func %s<U: Hashable>(_ u: U%s%s -> (%s, U)\n  func r%03d() -> %s\n", m, np ? ", " : "", preq.at + 1, srr, n, srr);
        add(&ct, "  public func r%03d() -> %s { return %s }\n", n, srw, mkr);
        add_member(t, RT_M_METHOD, req, "FTW", w, "F");
        t->cname = pname;
        add(o, "extension %s { @inline(never) public func %s<U: Hashable>(_ u: U%s", pname, m, np ? ", " : "");
        Text q2 = { 0 };
        for (int i = 0; i < np; i++) {
            const char *esc = !ps[i].type.is_fn && ps[i].type.req->kind == RT_TY_FUNC && ps[i].wit != RT_OWN_INOUT ? "@escaping " : "";
            add(&q2, "%s_ p%d: %s%s%s%s", i ? ", " : "", i, own_text(ps[i].wit), ps[i].variadic ? "" : esc, ps[i].type.sreq, ps[i].variadic ? "..." : "");
        }
        add(&q2, ")");
        add(o, "%s -> (%s, U) { out(\"%s \\(Self.self) \\(u)\"); return (r%03d(), u) } }\n", q2.at, srr, m, n);
        break;
    }
    case K_CASE: {
        RtCase *cs = NEWN(RtCase, 2);
        bool single = rnd(4) == 0;
        cs[0].name = m;
        int parts[4];
        for (int i = 0; i < np; i++) parts[i] = ps[i].type.k;
        cs[0].payload = !np ? NULL : np == 1 ? ps[0].type.wit : gPool[add_tuple(np, parts)].type;
        cs[0].indirect = np && rnd(3) == 0;
        cs[1].name = "zz";
        c->cases = cs;
        c->ncases = single ? 1 : 2;
        req->is_static = true;
        fr->result = param_type(0, 0);
        fr->throws = false;
        add(&ct, "  %scase %s", cs[0].indirect ? "indirect " : "", m);
        for (int i = 0; i < np; i++) add(&ct, "%s%s%s", i ? ", " : "(", ps[i].type.swit, i == np - 1 ? ")" : "");
        add(&ct, "\n%s", single ? "" : "  case zz\n");
        if (np) add(&pt, "  static func %s%s -> Self\n", m, preq.at);
        else { add(&pt, "  static var %s: Self { get }\n", m); req->kind = RT_DECL_VAR; req->type = param_type(0, 0); }
        w = (ConfWitness){ .kind = CONF_W_ENUM_CASE, .enum_case = &cs[0] };
        add_member(t, np ? RT_M_METHOD : RT_M_GETTER, req, np ? "FZTW" : "vgZTW", w, NULL);
        add(&mk, "%s.%s", cname, m);
        for (int i = 0; i < np; i++) add(&mk, "%s%s%s", i ? ", " : "(", make(&ps[i].type, i), i == np - 1 ? ")" : "");
        sh.len = 0;
        add(&sh, "({ switch x { case .%s", m);
        for (int i = 0; i < np; i++) add(&sh, "%slet p%d%s", i ? ", " : "(", i, i == np - 1 ? ")" : "");
        add(&sh, ": return \"%s\"", m);
        for (int i = 0; i < np; i++) add(&sh, " + %s", show(&ps[i].type, text("p%d", i)));
        add(&sh, "%s } }())", single ? "" : "; case .zz: return \"zz\"");
        break;
    }
    case K_KINDS: break;
    }
    if (opened && t->kind != K_DEFAULT) {
        /* The table has the accessors of the fields, the init and the members, in this order. */
        size_t before = 3u * (size_t)(words + generic) + 1u, count = before + (t->kind == K_STORED ? 0 : t->proto.nmembers);
        RtMethod *v = NEWN(RtMethod, count);
        for (size_t i = 0; i < count; i++)
            v[i] = (RtMethod){ .kind = i < before ? RT_M_METHOD : t->reqs[i - before].kind, .descriptor = text("x%zuTq", i), .instance = true };
        c->methods = v;
        c->nmethods = count;
        for (size_t i = 0; i < t->proto.nmembers; i++) {
            t->wits[i].kind = CONF_W_CLASS_METHOD;
            t->wits[i].method = &v[t->kind == K_STORED ? 3u * (size_t)stored_at + i : before + i];
            if (t->kind == K_STORED) ((RtMethod *)(uintptr_t)t->wits[i].method)->kind = t->reqs[i].kind;
            t->callee[i] = NULL;
        }
    }
    add(&pt, "}\n");
    add(&ct, "  public func text%03d() -> String { let x = self; return %s }\n}\n", n, sh.at);
    if (generic) {      /* what x.g holds is not known inside */
        char *g = strstr(ct.at, text(" \\(sh%d(x.g[0]))", garg_k));
        if (g) memset(g, ' ', strlen(text(" \\(sh%d(x.g[0]))", garg_k)));
    }
    add(o, "%s%s", pt.at, ct.at);
    if (opened) {
        add(o, "public class D%03d: %s {", n, cswift);
        const char *dw = named(pwit.at, cname, cswift), *dr = named(srw, cname, cswift);
        bool func = t->kind == K_VTABLE || t->kind == K_METHOD || t->kind == K_MUTATING || t->kind == K_STATIC;
        if (func) add(o, " public override %sfunc %s%s%s -> %s { out(\"derived\"); return %s }", t->kind == K_STATIC ? "class " : "", m, dw, ew, dr, mkr);
        if (t->kind == K_COMPUTED) add(o, " public override var %s: %s { get { out(\"derived\"); return super.%s } set { out(\"derived\"); super.%s = newValue } }", m, dr, m, m);
        add(o, " }\n");
    }

    /* the caller */
    gInCaller = true;
    add(&call, "@inline(never) @_optimize(none) @_semantics(\"optimize.sil.specialize.generic.never\") "
               "func call%03d<X: %s>(_ x: inout X, _ d: (X) -> String) where X.A == %s, X.B == %s {\n", n, pname,
        gPool[b.a].swift, gPool[b.b].swift);
    for (int i = 0; i < np; i++) if (ps[i].req == RT_OWN_INOUT) add(&call, "  var v%d%s = %s\n", i, ps[i].type.is_self && ps[i].type.opt ? ": X?" : "", make(&ps[i].type, 20 + i));
    Text args = { 0 };
    for (int i = 0; i < np; i++) {
        if (ps[i].req == RT_OWN_INOUT) add(&args, "%s&v%d", i ? ", " : "", i);
        else if (ps[i].variadic) add(&args, "%s%s, %s, %s", i ? ", " : "", make(&ps[i].type, 20), make(&ps[i].type, 21), make(&ps[i].type, 22));
        else add(&args, "%s%s", i ? ", " : "", make(&ps[i].type, 20 + i));
    }
    const char *a = args.at ? args.at : "";
    if (gm) a = text("\"hash me please, long\"%s%s", np ? ", " : "", a);
    Text shr = { 0 };
    if (is_void) add(&shr, "\"void\"");
    else if (pair) add(&shr, "%s + %s", show(&res, "r.0"), show(&second, "r.1"));
    else add(&shr, "%s", show(&res, "r"));
    add(&call, "  for f in [false, true] { failNow = f\n");
    if (*er) add(&call, "  do {\n");
    switch (t->kind) {
    case K_METHOD: case K_MUTATING: case K_VTABLE:
        add(&call, "    let r = %sx.%s(%s); out(%s)\n", tries, m, a, shr.at); break;
    case K_STATIC: add(&call, "    let r = %sX.%s(%s); out(%s)\n", tries, m, a, shr.at); break;
    case K_DEFAULT: add(&call, "    let (r, u) = x.%s(\"hash me please, long\"%s%s); out(%s + u)\n", m, np ? ", " : "", a, shr.at); break;
    case K_COMPUTED: case K_SUBSCRIPT: case K_STORED: {
        const char *lv = t->kind == K_SUBSCRIPT ? text("x[%s]", a) : text("x.%s", m);
        add(&call, "    do { let r = %s; out(%s) }\n    %s = %s\n    touch%03d(&%s)\n", lv, shr.at, lv, make(&res, 30), n, lv);
        break;
    }
    case K_INIT:
        add(&call, "    let r = X(%s: 5%s%s); out(\"\\((r as X?) == nil)\"); if let r = r as X? { out(d(r)) }\n", m, np ? ", " : "", a);
        break;
    case K_CASE: add(&call, "    let r = X.%s%s%s%s; out(d(r))\n", m, np ? "(" : "", a, np ? ")" : ""); break;
    case K_KINDS: break;
    }
    for (int i = 0; i < np; i++) if (ps[i].req == RT_OWN_INOUT) add(&call, "    out(%s)\n", show(&ps[i].type, text("v%d", i)));
    if (*er && ek == gErrN) add(&call, "  } catch { out(\"error \\(type(of: error as NSError)) \\((error as NSError).code)\") }\n");
    else if (*er) add(&call, "  } catch { out(\"error \\(sh%d(error%s))\") }\n", ek, err == 4 ? "" : text(" as! %s", gPool[ek].swift));
    add(&call, "  }\n  out(d(x))\n}\n");
    if (accessor || t->kind == K_SUBSCRIPT)
        add(o, "@inline(never) func touch%03d(_ x: inout %s) { out(\"touch \" + %s); x = %s }\n", n, srw, show(&res, "x"), make(&res, 40));
    add(o, "%s", call.at);
    add(run, "if only < 0 || only == %d { let i = 2; _ = i; var x%s = %s; call%03d(&x) { $0.text%03d() } }\n", n, generic ? text(": %s", cswift) : "", mk.at, n, n);
    if (opened) {
        char *open_paren = strchr(mk.at, '(');
        for (int i = 0; i < 2; i++)     /* the static type is the class, then the derived class */
            add(run, "if only < 0 || only == %d { let i = 2; _ = i; var x%s%s = D%03d%s; call%03d(&x) { $0.text%03d() } }\n", n, i ? "" : ": ",
                i ? "" : cswift, n, open_paren, n, n);
    }

    t->proto.decl = p;
    ConfAssociated *as = NEWN(ConfAssociated, 2);
    as[0].name = "A"; as[1].name = "B";
    ((const char **)(uintptr_t)p->assoc_names)[0] = "A";
    ((const char **)(uintptr_t)p->assoc_names)[1] = "B";
    t->proto.assocs = as;
    t->proto.nassocs = 2;
    t->proto.members = t->reqs;
    const RtType **at = NEWN(const RtType *, 2);
    at[0] = gPool[b.a].type; at[1] = gPool[b.b].type;
    t->conf = (ConfConformance){ .type = ctype, .proto = &t->proto, .context = &gModule, 
                                 .sig = !generic ? NULL : cond ? &context->sig : &c->sig, .conditions = csig.reqs, .nconditions = cond,
                                 .assoc_types = at, .witnesses = t->wits };
}

/* ---- Simple versions of the runtime type functions ---- */

#ifdef RT_STUBS

#ifndef REAL_LAYOUT

typedef struct { uint32_t size, align, xi; bool pod, takable, fixed; } Lay;

static Lay lay(const RtType *t);

static RtLayout *lay_fields(size_t n, const RtType *const *t, uint32_t start) {
    RtLayout *l = NEW(RtLayout);
    uint32_t *off = NEWN(uint32_t, n), at = start;
    *l = (RtLayout){ .fixed = true, .align = start ? 8 : 1, .pod = true, .bitwise_takable = true, .offsets = off };
    for (size_t i = 0; i < n; i++) {
        Lay f = lay(t[i]);
        l->fixed = l->fixed && f.fixed;
        l->pod = l->pod && f.pod;
        l->bitwise_takable = l->bitwise_takable && f.takable;
        at = (at + f.align - 1) / f.align * f.align;
        off[i] = at;
        at += f.size;
        if (f.align > l->align) l->align = f.align;
        if (f.xi > l->xi) l->xi = f.xi;
    }
    l->size = at;
    return l;
}

static const RtLayout *stub_layout(const RtType *t) {
    if (t->kind == RT_TY_TUPLE) {
        const RtType **e = NEWN(const RtType *, t->nelems);
        for (size_t i = 0; i < t->nelems; i++) e[i] = t->elems[i].type;
        return lay_fields(t->nelems, e, 0);
    }
    if (t->kind == RT_TY_NOMINAL && t->decl->kind == RT_DECL_STRUCT && !t->decl->layout.known) {
        const RtType **e = NEWN(const RtType *, t->decl->nfields);
        for (size_t i = 0; i < t->decl->nfields; i++)
            e[i] = rt_type_substitute(&gE, t->decl->fields[i].type, &t->decl->sig, t->args);
        RtLayout *l = lay_fields(t->decl->nfields, e, 0);
        for (size_t i = 0; i < t->decl->nfields; i++) if (t->decl->fields[i].ref == RT_REF_WEAK) l->bitwise_takable = false;
        return l;
    }
    Lay x = lay(t);
    RtLayout *l = NEW(RtLayout);
    *l = (RtLayout){ .fixed = x.fixed, .size = x.size, .align = x.align, .xi = x.xi, .pod = x.pod, .bitwise_takable = x.takable };
    return l;
}

static Lay lay(const RtType *t) {
    const Lay ref = { 8, 8, 0x7FFFFFFF, false, true, true };
    switch (t->kind) {
    case RT_TY_PARAM: case RT_TY_ASSOC: case RT_TY_OPAQUE: return (Lay){ .align = 1 };
    case RT_TY_BUILTIN: return ref;
    case RT_TY_FUNC: { Lay l = ref; l.size = 16; return l; }
    case RT_TY_METATYPE: if (conf_thin_metatype(t->result)) return (Lay){ 0, 1, 0, true, true, true };  /* fall through */
    case RT_TY_EXIST_METATYPE: { Lay l = ref; l.pod = true; return l; }
    case RT_TY_EXISTENTIAL: { Lay l = ref; l.size = t->any_object ? 8 : !t->nprotos ? 32 : t->protos[0]->is_error ? 8 : 16; return l; }
    case RT_TY_TUPLE: break;
    case RT_TY_NOMINAL:
        if (t->decl->kind == RT_DECL_CLASS) return ref;
        if (t->decl->layout.known) {
            const RtKnownLayout *k = &t->decl->layout;
            return (Lay){ k->size, k->align, k->xi, k->pod, k->bitwise_takable, true };
        }
        if (t->decl->kind == RT_DECL_ENUM) {
            if (t->nargs == 1) {
                Lay l = lay(t->args[0]);
                if (l.xi) l.xi--; else l.size++;
                return l;
            }
            Lay most = { 0, 1, 0, true, true, true };
            for (size_t i = 0; i < t->decl->ncases; i++) {
                const RtCase *c = &t->decl->cases[i];
                if (!c->payload) continue;
                Lay l = c->indirect ? ref : lay(c->payload);
                if (t->decl->ncases == 1 || l.xi) return l;     /* the only case, or an unused pattern for the other */
                l.size++;
                return l;
            }
            if (t->decl->ncases > 1) most.size = 1;
            return most;
        }
        break;
    default: break;
    }
    const RtLayout *l = stub_layout(t);
    return (Lay){ l->size, l->align, l->xi, l->pod, l->bitwise_takable, l->fixed };
}

const RtLayout *rt_layout(RtEmit *e, const RtType *t, const RtGenericSig *sig) { (void)e; (void)sig; return stub_layout(t); }

const RtLayout *rt_decl_layout(RtEmit *e, const RtDecl *d) {
    (void)e;
    const RtType **t = NEWN(const RtType *, d->nfields);
    for (size_t i = 0; i < d->nfields; i++) t[i] = d->fields[i].type;
    return lay_fields(d->nfields, t, d->kind == RT_DECL_CLASS ? (d->superclass ? 24 : 16) : 0);
}

const RtEnumLayout *rt_enum_layout(RtEmit *e, const RtDecl *d) { (void)e; (void)d; return NULL; }
const char *rt_symbol(RtEmit *e, const RtDecl *d, RtSymKind kind) { (void)kind; rt_refuse(e, "stub: symbol of %s", d->name); return NULL; }
const char *rt_field_offset_symbol(RtEmit *e, const RtDecl *d, const RtField *f) { (void)f; rt_refuse(e, "stub: offset in %s", d->name); return NULL; }

#endif /* REAL_LAYOUT */

size_t rt_key_arguments(const RtGenericSig *sig) {
    size_t n = 0;
    for (size_t i = 0; i < sig->ndepths; i++) n += sig->params_per_depth[i];
    for (size_t i = 0; i < sig->nreqs; i++) n += sig->reqs[i].kind == RT_REQ_CONFORMS;
    return n;
}

static void word(uint32_t w) { me_emit_u32(&gE.mod->me, gE.mod->secs.text, w); }

bool rt_emit_metadata(RtEmit *e, const RtType *t, const RtEnv *env, uint32_t request) {
    MeBuilder *m = &e->mod->me;
    int s = e->mod->secs.text;
    if (t->kind == RT_TY_PARAM && env) {
        size_t i = rt_sig_param_ordinal(env->sig, t->depth, t->index);
        if (env->kind == RT_ENV_FRAME) { word(me_ldr_x_imm(0, env->reg, (size_t)env->offset + 8 * i)); return true; }
        word(me_ldr_x_imm(0, env->reg, (size_t)env->offset));
        word(me_ldr_x_imm(0, 0, (env->decl->kind == RT_DECL_CLASS ? 80 : 16) + 8 * i));
        return true;
    }
    for (int i = 0; i < gPools; i++) {
        if (!rt_type_equal(gPool[i].type, t)) continue;
        me_emit_bl(m, s, text("_md%d", i));
        return true;
    }
    if (t->kind == RT_TY_NOMINAL && t->nargs == 1) {     /* Optional, Array and the generic conforming types */
        if (!rt_emit_metadata(e, t->args[0], env, 0)) return false;
        word(me_mov_x(1, 0));
        word(me_movz_x(0, (uint16_t)request));
        const char *std_name = t->decl->mangled;
        me_emit_bl(m, s, std_name ? text("_$s%sMa", std_name)
                                  : text("_$s1m4%s%sMa", t->decl->name, t->decl->kind == RT_DECL_CLASS ? "C" : "V"));
        return true;
    }
    if (t->kind == RT_TY_NOMINAL && t->decl->name[0] == 'C' && !t->nargs) {
        word(me_movz_x(0, (uint16_t)request));
        me_emit_bl(m, s, text("_$s1m4%s%sMa", t->decl->name, t->decl->kind == RT_DECL_CLASS ? "C" : t->decl->kind == RT_DECL_ENUM ? "O" : "V"));
        return true;
    }
    return rt_refuse(e, "stub: metadata of a type (kind %d)", (int)t->kind);
}

bool rt_emit_witness_table(RtEmit *e, const RtType *t, const RtDecl *proto, const RtEnv *env) {
    if (t->kind == RT_TY_PARAM && env && env->kind == RT_ENV_FRAME) {
        size_t n = rt_sig_param_count(env->sig);
        for (size_t i = 0; i < env->sig->nreqs; i++) {
            if (env->sig->reqs[i].proto == proto && rt_type_equal(env->sig->reqs[i].subject, t)) {
                word(me_ldr_x_imm(0, env->reg, (size_t)env->offset + 8 * (n + i)));
                return true;
            }
        }
    }
    int errors[] = { gErrI, gErrS, gErrB, gErrD, gErrN };
    for (int i = 0; i < 5; i++) {
        if (!proto->is_error || !rt_type_equal(gPool[errors[i]].type, t)) continue;
        me_emit_bl(&e->mod->me, e->mod->secs.text, text("_wt%d", errors[i]));
        return true;
    }
    return rt_refuse(e, "stub: witness table for %s", proto->name);
}

bool rt_emit_value_op(RtEmit *e, RtValueOp op, const RtType *t, int dst, int src, const RtEnv *env) {
    static const uint16_t at[] = { 16, 24, 32, 40, 8 };
    if (!rt_emit_metadata(e, t, env, 0)) return false;
    word(me_mov_x(op == RT_OP_DESTROY ? 1 : 2, 0));
    word(me_mov_x(0, dst));
    if (op != RT_OP_DESTROY) word(me_mov_x(1, src));
    word(0xF85F8000u | (op == RT_OP_DESTROY ? 1u : 2u) << 5 | 16u);
    word(me_ldr_x_imm(16, 16, at[op]));
    word(0xD63F0200u);
    return true;
}

static Test *gCurrent;
static int gNumber;             /* of gCurrent */
static char **gNames;
static size_t gNameCount;

/* Subscripts have no name of their own. */
static bool names_member(const char *symbol) {
    return gCurrent->kind == K_SUBSCRIPT || strstr(symbol, text("m%03d", gNumber));
}

/* The name that swiftc gave the thunk. */
const char *conf_witness_symbol(RtEmit *e, const ConfConformance *c, const ConfRequirement *r) {
    size_t i = (size_t)(r - gCurrent->reqs);
    for (size_t k = 0; k < gNameCount; k++) {
        size_t n = strlen(gNames[k]), l = strlen(gCurrent->suffix[i]);
        if (strncmp(gNames[k], text("_$s1m4%s", c->type->decl->name), 10) == 0 && n > l &&
            names_member(gNames[k]) &&
            strcmp(gNames[k] + n - l, gCurrent->suffix[i]) == 0) return gNames[k];
    }
    rt_refuse(e, "test: no thunk of swiftc for %s (%s)", c->type->decl->name, gCurrent->suffix[i]);
    return NULL;
}

/* The associated types, then the members in source order. The name of a requirement is that of its thunk in swiftc's
 * assembly, `Tj`, with another ending. */
const ConfEntry *conf_entries(RtEmit *e, const ConfProtocol *p, size_t *count) {
    ConfEntry *n = NEWN(ConfEntry, p->nassocs + p->nmembers);
    (void)e;
    *count = p->nassocs + p->nmembers;
    for (size_t i = 0; i < p->nassocs; i++) n[i] = (ConfEntry){ CONF_E_ASSOC_TYPE, i, NULL };
    for (size_t i = 0; i < p->nmembers; i++) {
        const char *want = gCurrent->suffix[i], *found = NULL;
        size_t l = strlen(want) - 2;
        for (size_t k = 0; k < gNameCount && !found; k++) {
            size_t len = strlen(gNames[k]);
            if (strncmp(gNames[k], text("_$s1m4%s", p->decl->name), 10) == 0 && len > l + 2 && names_member(gNames[k]) &&
                strcmp(gNames[k] + len - 2, "Tj") == 0 &&
                strncmp(gNames[k] + len - 2 - l, want, l) == 0) found = text("%.*sTq", (int)(len - 2), gNames[k]);
        }
        n[p->nassocs + i] = (ConfEntry){ CONF_E_MEMBER, i, found };
    }
    return n;
}

#endif /* RT_STUBS */

/* ---- Modes ---- */

static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *b = malloc((size_t)n + 1);
    if (!b || fread(b, 1, (size_t)n, f) != (size_t)n) exit(2);
    b[n] = 0;
    fclose(f);
    *len = (size_t)n;
    return b;
}

static void write_file(const char *path, const char *b, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(b, 1, n, f) != n || fclose(f)) { perror(path); exit(2); }
}

static void start(uint64_t seed) {
    arena_init(&gArena, 1u << 20);
    gE.arena = &gArena;
    gE.module = &gModule;
    gModule.kind = RT_DECL_MODULE;
    gModule.name = "m";
    gRandom = seed * 0x9E3779B97F4A7C15u + 1;
    fill_pool();
}

static int generate(int count, const char *path) {
    Text o = { 0 }, run = { 0 }, body = { 0 };
    for (int i = 0; i < count; i++) {
        Test t;
        build(&t, i, &body, &run);
    }
    add(&o, "import Foundation\n@inline(never) public func out(_ s: String) { print(s) }\nnonisolated(unsafe) public var failNow = false\n"
         "let only = CommandLine.arguments.count > 1 ? Int(CommandLine.arguments[1])! : -1\n");
    write_pool(&o);
    add(&o, "%s%sprint(\"alive \\(alive)\")\n", body.at, run.at);
    write_file(path, o.at, o.len);
    return 0;
}

#ifdef RT_STUBS

/* Names of functions whose label ends in `suffix`, for the callee of a witness. */
static const char *find_callee(char **names, size_t n, const Test *t, int index, const char *suffix) {
    char prefix[32], member[16];
    snprintf(prefix, sizeof(prefix), "_$s1m4%s", t->cname);
    snprintf(member, sizeof(member), "%s%03d", t->kind == K_INIT ? "m" : "4m", index);
    size_t l = strlen(suffix);
    for (size_t i = 0; i < n; i++) {
        size_t k = strlen(names[i]);
        if (k > l && strncmp(names[i], prefix, strlen(prefix)) == 0 && strcmp(names[i] + k - l, suffix) == 0 &&
            (t->kind == K_SUBSCRIPT || strstr(names[i], member))) return names[i];
    }
    return NULL;
}

static CgModule gTry, gMod;

static char *read_labels(const char *in) {
    size_t len, nl = 0, cap = 0;
    char *s = read_file(in, &len), **labels = NULL;
    for (char *p = s; *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p)) {
        if (strncmp(p, "_$s", 3) != 0 && strncmp(p, "\"_$s", 4) != 0) continue;
        size_t k = strcspn(p, ":\n");
        if (p[k] != ':') continue;
        if (nl == cap) { cap = cap ? cap * 2 : 1024; labels = realloc(labels, cap * sizeof(*labels)); if (!labels) abort(); }
        labels[nl++] = arena_copy_bytes(&gArena, p, k);
    }
    gNames = labels;
    gNameCount = nl;
    return s;
}

/* Dispatch thunks of all requirements, to be compared with those that swiftc makes for a module that evolves. */
static int dispatch(int count, const char *in, const char *obj) {
    int made = 0;
    Text dummy = { 0 }, dummy2 = { 0 };
    read_labels(in);
    cg_mod_init(&gMod, "m");
    gE.mod = &gMod;
    for (int i = 0; i < count; i++) {
        Test t;
        build(&t, i, &dummy, &dummy2);
        gCurrent = &t;
        gNumber = i;
        for (size_t r = 0; r < t.proto.nmembers; r++) {
            if (!conf_emit_dispatch_thunk(&gE, &t.proto, t.proto.nassocs + r)) {
                printf("test %d kind %d requirement %zu: refused: %s\n", i, (int)t.kind, r, gE.error ? gE.error : me_error(&gMod.me));
                gE.error = NULL;
            } else made++;
        }
    }
    printf("dispatch thunks: %d\n", made);
    return cg_mod_write_obj(&gMod, obj, CG_PLAT_MACOS) ? 0 : 1;
}

static int thunks(int count, const char *in, const char *asm_out, const char *obj) {
    char *s = read_labels(in), **labels = gNames;
    size_t nl = gNameCount;
    cg_mod_init(&gMod, "m");
    int made = 0, refused = 0;
    char **ours = calloc((size_t)count * 4 + 1, sizeof(*ours));
    size_t nours = 0;
    Text dummy = { 0 }, dummy2 = { 0 };
    for (int i = 0; i < count; i++) {
        Test t;
        build(&t, i, &dummy, &dummy2);
        gCurrent = &t;
        gNumber = i;
        for (size_t r = 0; r < t.proto.nmembers; r++) {
            if (t.callee[r]) {
                t.wits[r].symbol = find_callee(labels, nl, &t, i, t.callee[r]);
                if (!t.wits[r].symbol) { printf("test %d: no function %s\n", i, t.callee[r]); refused++; continue; }
            }
            /* first alone, so that a refusal does not spoil the object */
            cg_mod_init(&gTry, "m");
            gE.mod = &gTry;
            gE.error = NULL;
            const char *name = conf_emit_witness(&gE, &t.conf, r);
            const char *why = gE.error ? gE.error : me_error(&gTry.me);
            if (!name || why) {
                printf("test %d kind %d owner %c requirement %zu: refused: %s\n", i, (int)t.kind, t.owner, r, why ? why : "?");
                refused++;
                cg_mod_free(&gTry);
                continue;
            }
            cg_mod_free(&gTry);
            gE.mod = &gMod;
            gE.error = NULL;
            name = conf_emit_witness(&gE, &t.conf, r);
            if (!name) { printf("test %d: %s\n", i, gE.error); return 1; }
            ours[nours++] = (char *)(uintptr_t)name;
            gMod.me.syms[me_find_sym(&gMod.me, name)].is_ext = true;
            made++;
        }
    }
    if (me_error(&gMod.me) || !cg_mod_write_obj(&gMod, obj, CG_PLAT_MACOS)) { printf("object: %s\n", me_error(&gMod.me)); return 1; }
    /* the same assembly without the thunks that we made: their labels get another name */
    Text o = { 0 };
    for (char *p = s; *p;) {
        size_t k = strcspn(p, "\n"), colon = strcspn(p, ":\n");
        bool mine = false;
        if (p[colon] == ':' && colon > 4 && p[0] == '_' && strncmp(p + colon - 2, "TW", 2) == 0)
            for (size_t i = 0; i < nours && !mine; i++) mine = strlen(ours[i]) == colon && strncmp(ours[i], p, colon) == 0;
        add(&o, "%s%.*s\n", mine ? "_old" : "", (int)k, p);
        p += k + (p[k] == '\n');
    }
    write_file(asm_out, o.at, o.len);
    printf("thunks: %d made, %d refused\n", made, refused);
    return 0;
}

#endif

int main(int argc, char **argv) {
    if (argc == 5 && strcmp(argv[1], "gen") == 0) {
        start((uint64_t)atoi(argv[3]));
        return generate(atoi(argv[2]), argv[4]);
    }
#ifdef RT_STUBS
    if (argc == 6 && strcmp(argv[1], "dispatch") == 0) {
        start((uint64_t)atoi(argv[3]));
        return dispatch(atoi(argv[2]), argv[4], argv[5]);
    }
    if (argc == 7 && strcmp(argv[1], "thunks") == 0) {
        start((uint64_t)atoi(argv[3]));
        return thunks(atoi(argv[2]), argv[4], argv[5], argv[6]);
    }
#endif
    fprintf(stderr, "usage: see the top of test_conf_thunk.c\n");
    return 2;
}

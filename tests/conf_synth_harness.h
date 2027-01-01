#ifndef CONF_SYNTH_HARNESS_H
#define CONF_SYNTH_HARNESS_H

/* Tests derived members by meaning. All cases of a test become one module, in two versions: `orig` as it is written,
 * so that the reference compiler derives the members, and `hand`, where our derived members are inserted as if they
 * had been written. Both are built at -Onone and -O and must print the same.
 *
 *     static const ConfCase k_cases[] = {
 *         { .name = "points", .decls = "struct P1: Hashable { var x: Int }", .body = "print(P1(x: 1) == P1(x: 1))" },
 *     };
 *     static const ConfRefusal k_refusals[] = {
 *         { .name = "macro", .decls = "struct R: Equatable { #make }", .why = "macro" },
 *     };
 *     int main(int argc, char **argv) {
 *         return conf_harness_main(argc, argv, k_cases, CONF_COUNT(k_cases), k_refusals, CONF_COUNT(k_refusals));
 *     }
 *
 * The program writes files and checks refusals; it starts no other program:
 *     t out        checks all refusals and `has` / `hasnt`, writes out/orig, out/hand, out/run.sh; exit code 1 if
 *                  something failed
 *     t show X     prints the derived members of the cases whose names contain X
 * Then `bash out/run.sh` builds and compares, and prints CONF PASS or CONF FAIL in the last line.
 *
 * If the first case is called "helpers", its declarations are also there when the others are checked one by one.
 *
 * Names of types must differ between the cases, since they share a module. `body` is the body of a function in the
 * same file as `decls`; `other` goes to a second file. Each case needs a C identifier as its name.
 *
 * With CONF_STUB_CODABLE or CONF_STUB_VALUE defined, the harness supplies the functions of that file as refusals that
 * do not count, so that one part can be tested without the other. */

#include "conf_synth.h"
#include "parser.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CONF_COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))
#define CONF_MARKS 8

typedef struct ConfCase {
    const char *name;
    const char *decls;                  /* declarations at the top level */
    const char *body;                   /* statements that print */
    const char *other;                  /* declarations in another file of the module */
    const char *has[CONF_MARKS];        /* the printed derived members of this case contain these ... */
    const char *hasnt[CONF_MARKS];      /* ... and none of these */
    const char *import;                 /* "Foundation": the module then gets that import */
} ConfCase;

typedef struct ConfRefusal {
    const char *name;
    const char *decls;
    const char *other;
    const char *why;                    /* a part of the reason */
} ConfRefusal;

typedef struct ConfText {
    char *ptr;
    size_t len, cap;
} ConfText;

static void conf_put(ConfText *t, const char *s, size_t n) {
    if (t->len + n + 1 > t->cap) {
        t->cap = (t->len + n + 1) * 2;
        t->ptr = (char *)realloc(t->ptr, t->cap);
        if (!t->ptr) abort();
    }
    memcpy(t->ptr + t->len, s, n);
    t->len += n;
    t->ptr[t->len] = '\0';
}

static void conf_puts(ConfText *t, const char *s) {
    if (s) conf_put(t, s, strlen(s));
}

static void conf_printf(ConfText *t, const char *format, ...) {
    va_list a, b;
    va_start(a, format);
    va_copy(b, a);
    int n = vsnprintf(NULL, 0, format, a);
    va_end(a);
    char *s = (char *)malloc((size_t)n + 1);
    if (!s) abort();
    vsnprintf(s, (size_t)n + 1, format, b);
    va_end(b);
    conf_put(t, s, (size_t)n);
    free(s);
}

static bool conf_write(const char *dir, const char *name, const char *text) {
    ConfText path = {0};
    conf_printf(&path, "%s/%s", dir, name);
    FILE *f = fopen(path.ptr, "wb");
    bool ok = f && fwrite(text, 1, strlen(text), f) == strlen(text);
    if (f && fclose(f) != 0) ok = false;
    if (!ok) fprintf(stderr, "cannot write %s\n", path.ptr);
    free(path.ptr);
    return ok;
}

/* ---- Stubs for the part that is not under test ---- */

#define CONF_STUB(name) \
    bool name(DsCtx *c, const ConfFacts *f, const ConfSubject *s, ConfDerived *out) { \
        (void)f; \
        (void)out; \
        return ds_refuse(c, "stub", s->decl->loc, #name); \
    }
#ifdef CONF_STUB_CODABLE
CONF_STUB(conf_derive_encodable)
CONF_STUB(conf_derive_decodable)
#endif
#ifdef CONF_STUB_VALUE
CONF_STUB(conf_derive_equatable)
CONF_STUB(conf_derive_hashable)
CONF_STUB(conf_derive_comparable)
CONF_STUB(conf_derive_case_iterable)
CONF_STUB(conf_derive_raw_representable)
CONF_STUB(conf_derive_coding_key)
#endif

/* ---- The standard library, for tests ----
 * These programs run without an SDK image. In the compiler the answers come from real declarations, see ConfOutside. */

enum { P_EQ, P_HASH, P_CMP, P_ITER, P_RAW, P_KEY, P_EN, P_DE };
#define BIT(p) (1u << (p))
#define EXOTIC (1u << 8)            /* extensions of the protocol compare or hash */

typedef struct StdProto {
    const char *name;
    uint32_t bits;      /* itself and what it inherits */
} StdProto;

#define EH (BIT(P_EQ) | BIT(P_HASH))
#define EHC (EH | BIT(P_CMP))
#define COD (BIT(P_EN) | BIT(P_DE))

/* The first ones are in the order of k_proto_names, followed by Codable. */
static const StdProto k_std_protos[] = {
    { "Equatable", BIT(P_EQ) }, { "Hashable", EH }, { "Comparable", BIT(P_EQ) | BIT(P_CMP) },
    { "CaseIterable", BIT(P_ITER) }, { "RawRepresentable", BIT(P_RAW) }, { "CodingKey", BIT(P_KEY) },
    { "Encodable", BIT(P_EN) }, { "Decodable", BIT(P_DE) }, { "Codable", COD },
    { "Error", 0 }, { "Sendable", 0 }, { "SendableMetatype", 0 }, { "Copyable", 0 }, { "Escapable", 0 },
    { "BitwiseCopyable", 0 }, { "AnyObject", 0 }, { "Identifiable", 0 }, { "Actor", 0 }, { "AnyActor", 0 },
    { "GlobalActor", 0 }, { "Executor", 0 }, { "SerialExecutor", 0 }, { "TaskExecutor", 0 }, { "Clock", 0 },
    { "CustomStringConvertible", 0 }, { "CustomDebugStringConvertible", 0 }, { "LosslessStringConvertible", 0 },
    { "CustomReflectable", 0 }, { "CustomLeafReflectable", 0 }, { "CustomPlaygroundDisplayConvertible", 0 },
    { "TextOutputStream", 0 }, { "TextOutputStreamable", 0 }, { "Sequence", 0 }, { "Collection", 0 },
    { "BidirectionalCollection", 0 }, { "RandomAccessCollection", 0 }, { "MutableCollection", 0 },
    { "RangeReplaceableCollection", 0 }, { "LazySequenceProtocol", 0 }, { "LazyCollectionProtocol", 0 },
    { "IteratorProtocol", 0 }, { "AsyncSequence", 0 }, { "AsyncIteratorProtocol", 0 }, { "RangeExpression", 0 },
    { "ExpressibleByIntegerLiteral", 0 }, { "ExpressibleByFloatLiteral", 0 }, { "ExpressibleByStringLiteral", 0 },
    { "ExpressibleByBooleanLiteral", 0 }, { "ExpressibleByNilLiteral", 0 }, { "ExpressibleByArrayLiteral", 0 },
    { "ExpressibleByDictionaryLiteral", 0 }, { "ExpressibleByUnicodeScalarLiteral", 0 },
    { "ExpressibleByExtendedGraphemeClusterLiteral", 0 }, { "ExpressibleByStringInterpolation", 0 },
    { "StringInterpolationProtocol", 0 }, { "CVarArg", 0 }, { "RandomNumberGenerator", 0 }, { "Encoder", 0 },
    { "Decoder", 0 }, { "MirrorPath", 0 }, { "CodingKeyRepresentable", 0 }, { "InstantProtocol", EHC },
    { "SingleValueEncodingContainer", 0 }, { "SingleValueDecodingContainer", 0 }, { "UnkeyedEncodingContainer", 0 },
    { "UnkeyedDecodingContainer", 0 }, { "KeyedEncodingContainerProtocol", 0 },
    { "KeyedDecodingContainerProtocol", 0 },
    { "DurationProtocol", BIT(P_EQ) | BIT(P_CMP) | EXOTIC }, { "AdditiveArithmetic", BIT(P_EQ) },
    { "Numeric", BIT(P_EQ) }, { "SignedNumeric", BIT(P_EQ) }, { "Strideable", BIT(P_EQ) | BIT(P_CMP) | EXOTIC },
    { "BinaryInteger", EHC | EXOTIC }, { "FixedWidthInteger", EHC | EXOTIC }, { "SignedInteger", EHC | EXOTIC },
    { "UnsignedInteger", EHC | EXOTIC }, { "FloatingPoint", EHC | EXOTIC }, { "BinaryFloatingPoint", EHC | EXOTIC },
    { "StringProtocol", EHC | EXOTIC }, { "SIMD", EH | COD | EXOTIC }, { "SetAlgebra", BIT(P_EQ) | EXOTIC },
    { "OptionSet", BIT(P_EQ) | BIT(P_RAW) },
};

/* ---- Types of the standard library ---- */

typedef struct StdType {
    const char *name;
    uint32_t always;    /* conforms */
    uint32_t if_args;   /* conforms if every generic argument does */
} StdType;

static const StdType k_std_types[] = {
    { "NSObject", EH, 0 },
    { "Int", EHC | COD, 0 }, { "Int8", EHC | COD, 0 }, { "Int16", EHC | COD, 0 }, { "Int32", EHC | COD, 0 },
    { "Int64", EHC | COD, 0 }, { "Int128", EHC | COD, 0 }, { "UInt", EHC | COD, 0 }, { "UInt8", EHC | COD, 0 },
    { "UInt16", EHC | COD, 0 }, { "UInt32", EHC | COD, 0 }, { "UInt64", EHC | COD, 0 }, { "UInt128", EHC | COD, 0 },
    { "Float", EHC | COD, 0 }, { "Double", EHC | COD, 0 }, { "Float16", EHC | COD, 0 }, { "Bool", EH | COD, 0 },
    { "String", EHC | COD, 0 }, { "Substring", EHC, 0 }, { "Character", EHC, 0 }, { "Unicode.Scalar", EHC, 0 },
    { "UnicodeScalar", EHC, 0 }, { "String.Index", EHC, 0 }, { "StaticString", 0, 0 }, { "Void", 0, 0 },
    { "ObjectIdentifier", EHC, 0 }, { "AnyHashable", EH, 0 }, { "Duration", EHC | COD, 0 },
    { "AnyKeyPath", EH, 0 }, { "PartialKeyPath", EH, 0 }, { "KeyPath", EH, 0 }, { "WritableKeyPath", EH, 0 },
    { "ReferenceWritableKeyPath", EH, 0 }, { "OpaquePointer", EH, 0 }, { "UnsafeRawPointer", EHC, 0 },
    { "UnsafeMutableRawPointer", EHC, 0 }, { "UnsafePointer", EHC, 0 }, { "UnsafeMutablePointer", EHC, 0 },
    { "Hasher", 0, 0 },
    { "Never", EHC | COD, 0 }, { "AnyClass", 0, 0 }, { "CodingUserInfoKey", EH | BIT(P_RAW), 0 },
    { "Optional", 0, EH | COD }, { "Array", 0, EH | COD }, { "ContiguousArray", 0, EH | COD },
    { "ArraySlice", 0, EH | COD }, { "Dictionary", 0, EH | COD }, { "Set", EH, COD }, { "Result", 0, EH },
    { "Range", BIT(P_EQ), BIT(P_HASH) | COD }, { "ClosedRange", BIT(P_EQ), BIT(P_HASH) | COD }, { "Task", EH, 0 },
};


typedef struct ConfStd {
    const ConfFacts *facts;         /* of the files, for generic arguments */
} ConfStd;

/* `Swift.Int` and `Int` are "Int", `String.Index` is "String.Index". */
static void conf_std_name(const AstType *t, char *out, size_t size) {
    const AstType *base = t->as.named.base;
    StrView n = t->as.named.name.name;
    bool nested = base && base->kind == TYPE_NAMED && !sv_eq_cstr(base->as.named.name.name, "Swift");
    StrView b = nested ? base->as.named.name.name : sv_empty();
    snprintf(out, size, "%.*s%s%.*s", (int)b.len, b.ptr ? b.ptr : "", nested ? "." : "", (int)n.len, n.ptr);
}

static const StdProto *conf_std_proto(const AstType *t) {
    char name[96];
    if (t->kind != TYPE_NAMED) return NULL;
    conf_std_name(t, name, sizeof(name));
    for (size_t i = 0; i < sizeof(k_std_protos) / sizeof(k_std_protos[0]); i++) {
        if (strcmp(k_std_protos[i].name, name) == 0) return &k_std_protos[i];
    }
    return NULL;
}

static const StdType *conf_std_type(const AstType *t) {
    char name[96];
    if (t->kind != TYPE_NAMED) return NULL;
    conf_std_name(t, name, sizeof(name));
    for (size_t i = 0; i < sizeof(k_std_types) / sizeof(k_std_types[0]); i++) {
        if (strcmp(k_std_types[i].name, name) == 0) return &k_std_types[i];
    }
    return NULL;
}

static bool conf_std_place(void *ctx, const AstDecl *d) {
    (void)ctx;
    (void)d;
    return true;
}

static ConfAnswer conf_std_conforms(void *ctx, const ConfPlace *at, const AstType *type, const char *proto) {
    const ConfStd *s = (const ConfStd *)ctx;
    const StdProto *p = conf_std_proto(type);
    const StdType *t = conf_std_type(type);
    if (strcmp(proto, "ExpressibleByNilLiteral") == 0) {
        if (p) return strcmp(p->name, proto) == 0 ? CONF_YES : CONF_NO;
        return !t ? CONF_UNKNOWN : strcmp(t->name, "Optional") == 0 ? CONF_YES : CONF_NO;
    }
    for (uint32_t i = 0; i < CONF_PROTOCOL_COUNT; i++) {
        if (strcmp(conf_protocol_names[i], proto) != 0) continue;
        if (p) return CONF_NO;
        if (!t) return CONF_UNKNOWN;
        if (t->always & BIT(i)) return CONF_YES;
        if (!(t->if_args & BIT(i))) return CONF_NO;
        ConfAnswer all = CONF_YES;
        for (uint32_t k = 0; k < type->as.named.generic_arg_count; k++) {
            ConfAnswer a = s->facts->conforms(s->facts->ctx, at->holds, type->as.named.generic_args[k], proto);
            if (a == CONF_NO) return CONF_NO;
            if (a == CONF_UNKNOWN) all = CONF_UNKNOWN;
        }
        return type->as.named.generic_arg_count ? all : CONF_UNKNOWN;
    }
    return CONF_UNKNOWN;
}

static bool conf_std_says(void *ctx, const ConfPlace *at, const AstType *type, ConfName *out) {
    static const uint32_t k_compares = 1u << 0 | 1u << 2 | 1u << 3;     /* "==", "hash(into:)", "hashValue" */
    const StdProto *p = conf_std_proto(type);
    const StdType *t = conf_std_type(type);
    (void)ctx;
    (void)at;
    if (!p && !t) return false;
    *out = (ConfName){ .is_protocol = p ? CONF_YES : CONF_NO, .implies = p ? p->bits & ~EXOTIC : t->always };
    if (!p) return true;
    for (uint32_t i = 0; i < CONF_PROTOCOL_COUNT; i++) out->says |= strcmp(conf_protocol_names[i], p->name) == 0 ? BIT(i) : 0;
    if (strcmp(p->name, "Codable") == 0) out->says = COD;
    if (p->bits & EXOTIC) out->supplies = k_compares;
    return true;
}

static ConfAnswer conf_std_is_class(void *ctx, const ConfPlace *at, const AstType *type) {
    (void)ctx;
    (void)at;
    const StdType *t = conf_std_type(type);
    if (t && strcmp(t->name, "NSObject") == 0) return CONF_YES;
    return conf_std_proto(type) || t ? CONF_NO : CONF_UNKNOWN;
}

static ConfAnswer conf_std_init_throws(void *ctx, const ConfPlace *at, const AstType *type) {
    return conf_std_is_class(ctx, at, type) == CONF_YES ? CONF_NO : CONF_UNKNOWN;
}

static ConfAnswer conf_std_is_optional(void *ctx, const ConfPlace *at, const AstType *type, const AstType **wrapped) {
    const StdType *t = conf_std_type(type);
    (void)ctx;
    (void)at;
    if (!t) return conf_std_proto(type) ? CONF_NO : CONF_UNKNOWN;
    if (strcmp(t->name, "Optional") != 0) return CONF_NO;
    if (type->as.named.generic_arg_count == 1) *wrapped = type->as.named.generic_args[0];
    return CONF_YES;
}

static ConfAnswer conf_std_same(void *ctx, const ConfPlace *at, const AstType *type, const ConfPlace *other_at,
                                const AstType *other) {
    const void *a = conf_std_type(type), *b = conf_std_type(other);
    (void)ctx;
    (void)at;
    (void)other_at;
    if (!a) a = conf_std_proto(type);
    if (!b) b = conf_std_proto(other);
    if (!a || !b) return CONF_UNKNOWN;
    return a == b ? CONF_YES : CONF_NO;
}

/* `extension RawRepresentable where RawValue == Int, Self: Encodable` and so on. */
static ConfAnswer conf_std_codes(void *ctx, const ConfPlace *at, const AstType *raw, const char *requirement) {
    static const char *const k_coded[] = {
        "Bool", "String", "Double", "Float", "Int", "Int8", "Int16", "Int32", "Int64", "UInt", "UInt8", "UInt16", "UInt32", "UInt64",
    };
    const StdType *t = conf_std_type(raw);
    (void)ctx;
    (void)at;
    (void)requirement;
    for (size_t i = 0; t && i < sizeof(k_coded) / sizeof(k_coded[0]); i++) {
        if (strcmp(k_coded[i], t->name) == 0) return CONF_YES;
    }
    return t ? CONF_NO : CONF_UNKNOWN;
}

static const ConfFacts *conf_std_facts(Arena *arena, SourceFile *const *files, uint32_t count) {
    ConfStd *s = ARENA_ALLOC(arena, ConfStd);
    ConfOutside *o = ARENA_ALLOC(arena, ConfOutside);
    *o = (ConfOutside){ .ctx = s, .knows_place = conf_std_place, .conforms = conf_std_conforms, .name = conf_std_says, .is_class = conf_std_is_class,
                        .init_throws = conf_std_init_throws, .codes_raw_value = conf_std_codes,
                        .is_optional = conf_std_is_optional, .same_type = conf_std_same };
    s->facts = conf_facts_from_files(arena, files, count, o);
    return s->facts;
}

/* ---- One module ---- */

typedef struct ConfModule {
    Arena arena;
    DsCtx ctx;
    SourceFile *files[2];
    uint32_t count;
    ConfDerivedList list;
} ConfModule;

/* The first refusal that counts, or NULL. */
static const DsRefusal *conf_refusal(const ConfModule *m) {
    for (uint32_t i = 0; i < m->ctx.refusal_count; i++) {
        if (strcmp(m->ctx.refusals[i].pass, "stub") != 0) return &m->ctx.refusals[i];
    }
    return NULL;
}

static void conf_close(ConfModule *m) {
    arena_free(&m->arena);
}

/* False if a file has a syntax error; it is reported and the module closed then. */
static bool conf_open(ConfModule *m, const char *label, const char *a, const char *b) {
    memset(m, 0, sizeof(*m));
    arena_init(&m->arena, 1u << 20);
    const char *texts[2] = { a, b };
    m->count = b ? 2 : 1;
    StrView views[2];
    for (uint32_t i = 0; i < m->count; i++) views[i] = sv_from_cstr(texts[i]);
    const OperatorTable *ops = parse_operator_table(&m->arena, views, m->count);
    for (uint32_t i = 0; i < m->count; i++) {
        ParseResult r;
        memset(&r, 0, sizeof(r));
        m->files[i] = parse_source_file_with(&m->arena, texts[i], views[i].len, ops, &r);
        if (!m->files[i] || !r.ok) {
            printf("FAIL %s: syntax error in file %u, line %u: %s\n", label, i, r.first_error.loc.line,
                   r.first_error.msg ? r.first_error.msg : "?");
            conf_close(m);
            return false;
        }
    }
    ds_init(&m->ctx, &m->arena, ds_facts_from_files(&m->arena, m->files, m->count));
    const ConfFacts *facts = conf_std_facts(&m->arena, m->files, m->count);
    bool ok = conf_synthesize(&m->ctx, facts, m->files, m->count, &m->list);
    if (ok != (m->ctx.refusal_count == 0)) {
        printf("FAIL %s: the result does not agree with the list of refusals\n", label);
        conf_close(m);
        return false;
    }
    return true;
}

/* Names with a fixed spelling in symbols become what source has to write. */
static void conf_plain_names(AstDecl *d) {
    if (d->kind != DECL_FUNC) return;
    StrView name = d->as.func_decl.name.name;
    if (sv_eq_cstr(name, "__derived_struct_equals") || sv_eq_cstr(name, "__derived_enum_equals")) {
        d->as.func_decl.name.name = sv_from_cstr("==");
    } else if (sv_eq_cstr(name, "__derived_enum_less_than")) {
        d->as.func_decl.name.name = sv_from_cstr("<");
    } else {
        return;
    }
    uint32_t kept = 0;
    for (uint32_t i = 0; i < d->attrs.count; i++) {
        StrView attr = d->attrs.items[i].name;
        if (!sv_eq_cstr(attr, "@_implements") && !sv_eq_cstr(attr, "_implements")) d->attrs.items[kept++] = d->attrs.items[i];
    }
    d->attrs.count = kept;
}

static void conf_insert(ConfModule *m) {
    for (uint32_t i = 0; i < m->list.count; i++) {
        const ConfDerived *it = &m->list.items[i];
        for (uint32_t k = 0; k < it->member_count; k++) {
            AstDecl *to = it->homes[k] ? it->homes[k] : it->where;
            uint32_t old = to->as.type_decl.member_count;
            AstDecl **members = ARENA_ALLOC_N(&m->arena, AstDecl *, old + 1);
            if (old > 0) memcpy(members, to->as.type_decl.members, sizeof(AstDecl *) * old);
            conf_plain_names(it->members[k]);
            members[old] = it->members[k];
            to->as.type_decl.members = members;
            to->as.type_decl.member_count = old + 1;
        }
    }
}

/* The derived members as text. */
static const char *conf_print(ConfModule *m, ConfText *out) {
    DsPrintOptions o = { .keep_dollar = true };
    conf_puts(out, "");
    for (uint32_t i = 0; i < m->list.count; i++) {
        const ConfDerived *it = &m->list.items[i];
        StrView name = it->type->as.type_decl.name.name;
        conf_printf(out, "// %.*s: %s%s in %s\n", (int)name.len, name.ptr, it->proto, it->implied ? " (implied)" : "",
                    it->where->kind == DECL_EXTENSION ? "an extension" : "the type");
        for (uint32_t k = 0; k < it->member_count; k++) {
            const char *why = NULL, *text = ds_print_decl(&m->arena, it->members[k], &o, &why);
            conf_printf(out, "/* %s */ ", it->requirements[k] ? it->requirements[k] : "helper");
            if (text) conf_puts(out, text);
            else conf_printf(out, "UNPRINTABLE: %s", why ? why : "?");
            conf_puts(out, "\n");
        }
    }
    return out->ptr;
}

static bool conf_check_marks(const ConfCase *k, const char *text) {
    bool ok = true;
    for (uint32_t i = 0; i < CONF_MARKS; i++) {
        if (k->has[i] && !strstr(text, k->has[i])) {
            printf("FAIL %s: the derived members lack \"%s\"\n%s", k->name, k->has[i], text);
            ok = false;
        }
        if (k->hasnt[i] && strstr(text, k->hasnt[i])) {
            printf("FAIL %s: the derived members contain \"%s\"\n%s", k->name, k->hasnt[i], text);
            ok = false;
        }
    }
    if (strstr(text, "UNPRINTABLE")) {
        printf("FAIL %s: cannot be printed\n%s", k->name, text);
        ok = false;
    }
    return ok;
}

/* ---- The whole test ---- */

/* Every file it reads is written anew by the same run, and a failed step leaves an exit code that fails the test. */
static const char k_conf_script[] =
    "#!/bin/bash\n"
    "# Builds both versions twice and compares what they print. Two builds at a time.\n"
    "cd \"$(dirname \"$0\")\" || exit 1\n"
    "export SWIFT_DETERMINISTIC_HASHING=1\n"
    "sdk=$(xcrun --show-sdk-path)\n"
    "build() { # version, optimization\n"
    "  : > \"$1/$2.out\"\n"
    "  xcrun swiftc -swift-version 6 -target arm64-apple-macosx15.0 -sdk \"$sdk\" -module-name ConfTest \"-$2\" -wmo \\\n"
    "    -suppress-warnings \"$1/main.swift\" \"$1/a.swift\" \"$1/b.swift\" -o \"$1/$2\" > \"$1/$2.err\" 2>&1 &&\n"
    "    perl -e 'alarm 10; exec @ARGV' \"$1/$2\" > \"$1/$2.out\" 2>> \"$1/$2.err\"\n"
    "  echo $? > \"$1/$2.code\"\n"
    "}\n"
    "bad=0\n"
    "for o in Onone O; do\n"
    "  build orig $o & build hand $o & wait\n"
    "  for v in orig hand; do\n"
    "    code=$(cat \"$v/$o.code\")\n"
    "    [ \"$code\" = 0 ] && continue\n"
    "    echo \"$v $o: exit code $code\"; bad=1\n"
    "    grep -m 20 -A 3 error: \"$v/$o.err\" || tail -5 \"$v/$o.err\"\n"
    "  done\n"
    "  diff \"orig/$o.out\" \"hand/$o.out\" > \"$o.diff\" 2>&1 || { echo \"$o: different output\"; head -20 \"$o.diff\"; bad=1; }\n"
    "done\n"
    "diff orig/Onone.out orig/O.out > /dev/null || echo 'note: the original prints something else at -O'\n"
    "# In the second version nothing may be left to derive.\n"
    "xcrun swiftc -frontend -typecheck -print-ast -swift-version 6 -target arm64-apple-macosx15.0 -sdk \"$sdk\" \\\n"
    "  -module-name ConfTest hand/main.swift hand/a.swift hand/b.swift > hand/ast.txt 2> hand/ast.err\n"
    "[ -s hand/ast.txt ] || { echo 'no tree of the second version'; bad=1; }\n"
    "left=$(grep -c '__derived_' hand/ast.txt)\n"
    "[ \"$left\" = 0 ] || { echo \"$left members are still derived\"; grep -m 10 '__derived_' hand/ast.txt; bad=1; }\n"
    "echo \"lines compared: $(wc -l < orig/Onone.out) at -Onone, $(wc -l < orig/O.out) at -O\"\n"
    "if [ $bad = 0 ]; then echo 'CONF PASS'; else echo 'CONF FAIL'; exit 1; fi\n";

static bool conf_write_versions(const char *dir, const char *main_text, const char *const orig[2],
                                const char *const hand[2]) {
    const char *names[2] = { "orig", "hand" };
    mkdir(dir, 0755);
    bool ok = conf_write(dir, "run.sh", k_conf_script);
    for (uint32_t v = 0; v < 2 && ok; v++) {
        const char *const *texts = v ? hand : orig;
        ConfText sub = {0};
        conf_printf(&sub, "%s/%s", dir, names[v]);
        mkdir(sub.ptr, 0755);
        ok = conf_write(sub.ptr, "a.swift", texts[0]) && conf_write(sub.ptr, "b.swift", texts[1]) &&
             conf_write(sub.ptr, "main.swift", main_text);
        free(sub.ptr);
    }
    return ok;
}

static bool conf_emit(const char *dir, const ConfCase *cases, uint32_t count) {
    ConfText a = {0}, b = {0}, main_text = {0};
    conf_puts(&main_text, "");
    for (uint32_t i = 0; i < count; i++) {
        bool seen = !cases[i].import;
        for (uint32_t j = 0; j < i && !seen; j++) seen = cases[j].import && strcmp(cases[j].import, cases[i].import) == 0;
        if (seen) continue;
        conf_printf(&a, "import %s\n", cases[i].import);
        conf_printf(&b, "import %s\n", cases[i].import);
    }
    for (uint32_t i = 0; i < count; i++) {
        const ConfCase *k = &cases[i];
        conf_printf(&a, "%s\nfunc test_%s() {\n%s\n}\n", k->decls, k->name, k->body);
        conf_printf(&b, "%s\n", k->other ? k->other : "");
        conf_printf(&main_text, "print(\"== %s\")\ntest_%s()\n", k->name, k->name);
    }
    ConfModule m;
    bool ok = conf_open(&m, "all cases together", a.ptr, b.ptr);
    if (ok) {
        const DsRefusal *r = conf_refusal(&m);
        if (r) printf("FAIL all cases together: refused at line %u: %s: %s\n", r->loc.line, r->pass, r->why);
        ok = !r;
        conf_insert(&m);
        const char *orig[2] = { a.ptr, b.ptr }, *hand[2] = { NULL, NULL }, *why = NULL;
        for (uint32_t i = 0; i < 2; i++) {
            hand[i] = ds_print_file(&m.arena, m.files[i], NULL, &why);
            if (hand[i]) continue;
            printf("FAIL all cases together: cannot be printed: %s\n", why ? why : "?");
            ok = false;
        }
        if (hand[0] && hand[1] && !conf_write_versions(dir, main_text.ptr, orig, hand)) ok = false;
        conf_close(&m);
    }
    free(a.ptr);
    free(b.ptr);
    free(main_text.ptr);
    return ok;
}

static bool conf_check_case(const ConfCase *k, const ConfCase *helpers, bool show) {
    ConfModule m;
    ConfText t = {0}, other = {0};
    if (helpers && helpers != k) conf_puts(&other, helpers->decls);
    if (k->other) {
        conf_puts(&other, "\n");
        conf_puts(&other, k->other);
    }
    if (!conf_open(&m, k->name, k->decls, other.ptr)) {
        free(other.ptr);
        return false;
    }
    const char *text = conf_print(&m, &t);
    if (show) printf("==== %s\n%s", k->name, text);
    const DsRefusal *r = conf_refusal(&m);
    if (r) printf("FAIL %s: refused at line %u: %s: %s\n", k->name, r->loc.line, r->pass, r->why);
    bool ok = conf_check_marks(k, text) && !r;
    conf_close(&m);
    free(t.ptr);
    free(other.ptr);
    return ok;
}

static bool conf_check_refusal(const ConfRefusal *k) {
    ConfModule m;
    if (!conf_open(&m, k->name, k->decls, k->other)) return false;
    bool found = false;
    for (uint32_t i = 0; i < m.ctx.refusal_count; i++) {
        const DsRefusal *r = &m.ctx.refusals[i];
        if (strcmp(r->pass, "stub") != 0 && strstr(r->why, k->why)) found = true;
    }
    if (!found) {
        const DsRefusal *r = conf_refusal(&m);
        ConfText t = {0};
        printf("FAIL %s: must be refused with \"%s\", but %s%s\n%s", k->name, k->why,
               r ? "the reason is: " : "is not refused", r ? r->why : "", r ? "" : conf_print(&m, &t));
        free(t.ptr);
    }
    conf_close(&m);
    return found;
}

static int conf_harness_main(int argc, char **argv, const ConfCase *cases, uint32_t count, const ConfRefusal *refusals,
                             uint32_t refusal_count) {
    setvbuf(stdout, NULL, _IOLBF, 0);
    const char *show = argc > 2 && strcmp(argv[1], "show") == 0 ? argv[2] : NULL;
    const ConfCase *helpers = count > 0 && strcmp(cases[0].name, "helpers") == 0 ? &cases[0] : NULL;
    uint32_t failed = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (show && !strstr(cases[i].name, show)) continue;
        if (!conf_check_case(&cases[i], helpers, show != NULL)) failed++;
    }
    if (show) return failed ? 1 : 0;
    for (uint32_t i = 0; i < refusal_count; i++) {
        if (!conf_check_refusal(&refusals[i])) failed++;
    }
    if (argc > 1 && !conf_emit(argv[1], cases, count)) failed++;
    printf("%u cases, %u refusals, %u failed\n", count, refusal_count, failed);
    return failed ? 1 : 0;
}

#endif /* CONF_SYNTH_HARNESS_H */

/*
 * rt_std.c — descriptions of standard library and Foundation types, and small operations on descriptions.
 * Types with `fields` or `cases` have a layout that follows from them (they are frozen); others carry a known layout or
 * are resilient.
 */
#include "rt_source.h"

#include <stdarg.h>
#include <stdio.h>

bool rt_refuse(RtEmit *e, const char *fmt, ...) {
    if (e->error) return false;
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    char *text = n < 0 ? NULL : (char *)arena_alloc(e->arena, (size_t)n + 1u, 1);
    if (text) vsnprintf(text, (size_t)n + 1u, fmt, ap);
    va_end(ap);
    e->error = text ? text : "out of memory";
    if (e->mod) me_fail(&e->mod->me, e->error);
    return false;
}

#define XI_WORD 0x7FFFFFFFu

/* K_REF: one reference that may be an Objective-C object; K_NATIVE: one that is always a Swift object */
typedef enum { K_POD, K_POINTER, K_REF, K_NATIVE, K_STRING, K_BOOL, K_DATA, K_FROM_FIELDS, K_RESILIENT, K_PROTO, K_C } Kind;

typedef struct {
    const char *name, *module, *mangled;    /* mangled: standard substitution, or NULL */
    RtDeclKind kind;
    Kind layout;
    uint32_t size, align;
    const char *params;                     /* one letter per parameter: 'T' plain, 'N' need not be copyable or
                                             * escapable, 'H' Hashable, 'E' Error, 'B' Comparable */
    const char *members;                    /* fields "name:Type;", cases "name(T);name", protocols: associated types */
    const char *inherited;                  /* protocols */
} StdRow;

static const StdRow kStd[] = {
    { "Int", "Swift", "Si", RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "Int8", "Swift", NULL, RT_DECL_STRUCT, K_POD, 1, 1, "", NULL, NULL },
    { "Int16", "Swift", NULL, RT_DECL_STRUCT, K_POD, 2, 2, "", NULL, NULL },
    { "Int32", "Swift", NULL, RT_DECL_STRUCT, K_POD, 4, 4, "", NULL, NULL },
    { "Int64", "Swift", NULL, RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "UInt", "Swift", "Su", RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "UInt8", "Swift", NULL, RT_DECL_STRUCT, K_POD, 1, 1, "", NULL, NULL },
    { "UInt16", "Swift", NULL, RT_DECL_STRUCT, K_POD, 2, 2, "", NULL, NULL },
    { "UInt32", "Swift", NULL, RT_DECL_STRUCT, K_POD, 4, 4, "", NULL, NULL },
    { "UInt64", "Swift", NULL, RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "Double", "Swift", "Sd", RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "Float", "Swift", "Sf", RT_DECL_STRUCT, K_POD, 4, 4, "", NULL, NULL },
    { "Bool", "Swift", "Sb", RT_DECL_STRUCT, K_BOOL, 1, 1, "", NULL, NULL },
    { "String", "Swift", "SS", RT_DECL_STRUCT, K_STRING, 16, 8, "", NULL, NULL },
    { "Character", "Swift", "SJ", RT_DECL_STRUCT, K_FROM_FIELDS, 0, 0, "", "_str:String;", NULL },
    { "Array", "Swift", "Sa", RT_DECL_STRUCT, K_REF, 8, 8, "T", NULL, NULL },
    { "ContiguousArray", "Swift", NULL, RT_DECL_STRUCT, K_NATIVE, 8, 8, "T", NULL, NULL },
    { "Dictionary", "Swift", "SD", RT_DECL_STRUCT, K_REF, 8, 8, "HT", NULL, NULL },
    { "Set", "Swift", "Sh", RT_DECL_STRUCT, K_REF, 8, 8, "H", NULL, NULL },
    { "Optional", "Swift", "Sq", RT_DECL_ENUM, K_FROM_FIELDS, 0, 0, "T", "none;some(0);", NULL },
    { "Result", "Swift", NULL, RT_DECL_ENUM, K_FROM_FIELDS, 0, 0, "NE", "success(0);failure(1);", NULL },
    { "Never", "Swift", NULL, RT_DECL_ENUM, K_FROM_FIELDS, 0, 0, "", "", NULL },
    { "Range", "Swift", "Sn", RT_DECL_STRUCT, K_FROM_FIELDS, 0, 0, "B", "lowerBound:0;upperBound:0;", NULL },
    { "ClosedRange", "Swift", "SN", RT_DECL_STRUCT, K_FROM_FIELDS, 0, 0, "B", "lowerBound:0;upperBound:0;", NULL },
    { "ObjectIdentifier", "Swift", "SO", RT_DECL_STRUCT, K_POINTER, 8, 8, "", NULL, NULL },
    { "UnsafePointer", "Swift", "SP", RT_DECL_STRUCT, K_POINTER, 8, 8, "T", NULL, NULL },
    { "UnsafeMutablePointer", "Swift", "Sp", RT_DECL_STRUCT, K_POINTER, 8, 8, "T", NULL, NULL },
    { "UnsafeRawPointer", "Swift", "SV", RT_DECL_STRUCT, K_POINTER, 8, 8, "", NULL, NULL },
    { "UnsafeMutableRawPointer", "Swift", "Sv", RT_DECL_STRUCT, K_POINTER, 8, 8, "", NULL, NULL },
    { "OpaquePointer", "Swift", NULL, RT_DECL_STRUCT, K_POINTER, 8, 8, "", NULL, NULL },
    { "CGFloat", "CoreGraphics", NULL, RT_DECL_STRUCT, K_POD, 8, 8, "", NULL, NULL },
    { "CGPoint", "__C", NULL, RT_DECL_STRUCT, K_C, 16, 8, "", NULL, NULL },
    { "CGSize", "__C", NULL, RT_DECL_STRUCT, K_C, 16, 8, "", NULL, NULL },
    { "CGRect", "__C", NULL, RT_DECL_STRUCT, K_C, 32, 8, "", NULL, NULL },
    { "Date", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "Data", "Foundation", NULL, RT_DECL_STRUCT, K_DATA, 16, 8, "", NULL, NULL },
    { "UUID", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "URL", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "Locale", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "IndexPath", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "IndexSet", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "DateComponents", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "DateInterval", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "Calendar", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "TimeZone", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "URLRequest", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "URLComponents", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "CharacterSet", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "AttributedString", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "Notification", "Foundation", NULL, RT_DECL_STRUCT, K_RESILIENT, 0, 0, "", NULL, NULL },
    { "Substring", "Swift", "Ss", RT_DECL_STRUCT, K_FROM_FIELDS, 0, 0, "", "_start:Int;_end:Int;_base:String;", NULL },
    { "Duration", "Swift", NULL, RT_DECL_STRUCT, K_POD, 16, 8, "", NULL, NULL },
    { "AnyIterator", "Swift", NULL, RT_DECL_STRUCT, K_NATIVE, 8, 8, "T", NULL, NULL },
    { "AnySequence", "Swift", NULL, RT_DECL_STRUCT, K_NATIVE, 8, 8, "T", NULL, NULL },
    { "UnsafeBufferPointer", "Swift", "SR", RT_DECL_STRUCT, K_POD, 16, 8, "T", NULL, NULL },
    { "UnsafeMutableBufferPointer", "Swift", "Sr", RT_DECL_STRUCT, K_POD, 16, 8, "T", NULL, NULL },
    { "UnsafeRawBufferPointer", "Swift", "SW", RT_DECL_STRUCT, K_POD, 16, 8, "", NULL, NULL },
    { "UnsafeMutableRawBufferPointer", "Swift", "Sw", RT_DECL_STRUCT, K_POD, 16, 8, "", NULL, NULL },
    { "Task", "_Concurrency", "ScT", RT_DECL_STRUCT, K_NATIVE, 8, 8, "TE", NULL, NULL },
    { "NSString", "__C", NULL, RT_DECL_CLASS, K_REF, 8, 8, "", NULL, NULL },
    { "NSObject", "__C", NULL, RT_DECL_CLASS, K_REF, 8, 8, "", NULL, NULL },
    /* protocols: `members` lists the associated types */
    { "Equatable", "Swift", "SQ", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "Hashable", "Swift", "SH", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Equatable" },
    { "Comparable", "Swift", "SL", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Equatable" },
    { "Encodable", "Swift", "SE", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "Decodable", "Swift", "Se", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "Error", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Sendable" },
    { "Sendable", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "CaseIterable", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "AllCases;", "" },
    { "Identifiable", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "ID;", "" },
    { "RawRepresentable", "Swift", "SY", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "RawValue;", "" },
    { "CustomStringConvertible", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "CustomDebugStringConvertible", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "CodingKey", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "", "CustomDebugStringConvertible CustomStringConvertible Sendable" },
    { "IteratorProtocol", "Swift", "St", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "Element;", "" },
    { "Sequence", "Swift", "ST", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "Element;Iterator;", "" },
    { "Collection", "Swift", "Sl", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "Index;Indices;SubSequence;", "Sequence" },
    { "BidirectionalCollection", "Swift", "SK", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Collection" },
    { "RandomAccessCollection", "Swift", "Sk", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "BidirectionalCollection" },
    { "MutableCollection", "Swift", "SM", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Collection" },
    { "RangeReplaceableCollection", "Swift", "Sm", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Collection" },
    { "StringProtocol", "Swift", "Sy", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "UTF8View;UTF16View;UnicodeScalarView;", "BidirectionalCollection Comparable ExpressibleByStringInterpolation Hashable LosslessStringConvertible TextOutputStream TextOutputStreamable" },
    { "AdditiveArithmetic", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Equatable" },
    { "Numeric", "Swift", "Sj", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "Magnitude;", "AdditiveArithmetic ExpressibleByIntegerLiteral" },
    { "SignedNumeric", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "Numeric" },
    { "BinaryInteger", "Swift", "Sz", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "Words;", "CustomStringConvertible Hashable Numeric Strideable" },
    { "SignedInteger", "Swift", "SZ", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "BinaryInteger SignedNumeric" },
    { "UnsignedInteger", "Swift", "SU", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "BinaryInteger" },
    { "FloatingPoint", "Swift", "SF", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "Exponent;", "Hashable SignedNumeric Strideable" },
    { "Strideable", "Swift", "Sx", RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "Stride;", "Comparable" },
    { "SetAlgebra", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "Element;", "Equatable ExpressibleByArrayLiteral" },
    { "OptionSet", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "RawRepresentable SetAlgebra" },
    { "LosslessStringConvertible", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "", "CustomStringConvertible" },
    { "TextOutputStream", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "TextOutputStreamable", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "ExpressibleByArrayLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "ArrayLiteralElement;", "" },
    { "ExpressibleByIntegerLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "IntegerLiteralType;", "" },
    { "ExpressibleByUnicodeScalarLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "UnicodeScalarLiteralType;", "" },
    { "ExpressibleByExtendedGraphemeClusterLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "ExtendedGraphemeClusterLiteralType;", "ExpressibleByUnicodeScalarLiteral" },
    { "ExpressibleByStringLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "StringLiteralType;", "ExpressibleByExtendedGraphemeClusterLiteral" },
    { "ExpressibleByStringInterpolation", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "StringInterpolation;", "ExpressibleByStringLiteral" },
    { "StringInterpolationProtocol", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "StringLiteralType;", "" },
    { "_ExpressibleByBuiltinIntegerLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "_ExpressibleByBuiltinUnicodeScalarLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL, "", "" },
    { "_ExpressibleByBuiltinExtendedGraphemeClusterLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "", "_ExpressibleByBuiltinUnicodeScalarLiteral" },
    { "_ExpressibleByBuiltinStringLiteral", "Swift", NULL, RT_DECL_PROTOCOL, K_PROTO, 0, 0, NULL,
      "", "_ExpressibleByBuiltinExtendedGraphemeClusterLiteral" },
};
#define NSTD (sizeof(kStd) / sizeof(kStd[0]))

/* What the protocols above demand of their associated types. Same-type requirements are not listed: a signature that
 * repeats one of them is not recognized as redundant. */
static const struct { const char *proto, *assoc, *conforms; } kDemands[] = {
    { "CaseIterable", "AllCases", "Collection" },
    { "Identifiable", "ID", "Hashable" },
    { "Sequence", "Iterator", "IteratorProtocol" },
    { "Collection", "Index", "Comparable" },
    { "Collection", "Indices", "Collection" },
    { "Collection", "SubSequence", "Collection" },
    { "BidirectionalCollection", "Indices", "BidirectionalCollection" },
    { "BidirectionalCollection", "SubSequence", "BidirectionalCollection" },
    { "RandomAccessCollection", "Indices", "RandomAccessCollection" },
    { "RandomAccessCollection", "SubSequence", "RandomAccessCollection" },
    { "MutableCollection", "SubSequence", "MutableCollection" },
    { "RangeReplaceableCollection", "SubSequence", "RangeReplaceableCollection" },
    { "StringProtocol", "UTF8View", "Collection" },
    { "StringProtocol", "UTF16View", "BidirectionalCollection" },
    { "StringProtocol", "UnicodeScalarView", "BidirectionalCollection" },
    { "StringProtocol", "SubSequence", "StringProtocol" },
    { "Numeric", "Magnitude", "Comparable" },
    { "Numeric", "Magnitude", "Numeric" },
    { "BinaryInteger", "Magnitude", "BinaryInteger" },
    { "BinaryInteger", "Words", "RandomAccessCollection" },
    { "FloatingPoint", "Exponent", "SignedInteger" },
    { "Strideable", "Stride", "Comparable" },
    { "Strideable", "Stride", "SignedNumeric" },
    { "ExpressibleByIntegerLiteral", "IntegerLiteralType", "_ExpressibleByBuiltinIntegerLiteral" },
    { "ExpressibleByUnicodeScalarLiteral", "UnicodeScalarLiteralType", "_ExpressibleByBuiltinUnicodeScalarLiteral" },
    { "ExpressibleByExtendedGraphemeClusterLiteral", "ExtendedGraphemeClusterLiteralType", "_ExpressibleByBuiltinExtendedGraphemeClusterLiteral" },
    { "ExpressibleByStringLiteral", "StringLiteralType", "_ExpressibleByBuiltinStringLiteral" },
    { "ExpressibleByStringInterpolation", "StringInterpolation", "StringInterpolationProtocol" },
    { "StringInterpolationProtocol", "StringLiteralType", "_ExpressibleByBuiltinStringLiteral" },
};
#define NDEMANDS (sizeof(kDemands) / sizeof(kDemands[0]))

/* The declarations that one object has used so far. */
typedef struct StdCache {
    RtDecl decls[NSTD];
    bool ready[NSTD];
    uint16_t slots[256];        /* row + 1 by hash of the name; the table is less than half as long */
    RtDecl modules[8];
    size_t nmodules;
} StdCache;

_Static_assert(NSTD < 128, "make StdCache.slots longer");

static uint32_t name_hash(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h ^ (h >> 13);
}

static StdCache *std_cache(RtEmit *e) {
    if (e->std) return (StdCache *)e->std;
    StdCache *c = ARENA_ALLOC(e->arena, StdCache);
    for (size_t i = 0; i < NSTD; i++) {
        uint32_t h = name_hash(kStd[i].name);
        while (c->slots[h & 255u]) h++;
        c->slots[h & 255u] = (uint16_t)(i + 1u);
    }
    e->std = c;
    return c;
}

static const RtDecl *std_module(RtEmit *e, const char *name) {
    StdCache *c = std_cache(e);
    for (size_t i = 0; i < c->nmodules; i++)
        if (strcmp(c->modules[i].name, name) == 0) return &c->modules[i];
    RtDecl *m = &c->modules[c->nmodules++];     /* the table names five modules */
    m->kind = RT_DECL_MODULE;
    m->origin = RT_ORIGIN_EXTERNAL;
    m->access = RT_ACCESS_PUBLIC;
    m->name = name;
    return m;
}

const RtType *rt_type_param(RtEmit *e, unsigned depth, unsigned index) {
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    t->kind = RT_TY_PARAM;
    t->depth = depth;
    t->index = index;
    return t;
}

const RtType *rt_type_apply(RtEmit *e, const RtDecl *d, const RtType *const *args, size_t nargs) {
    RtType *t = ARENA_ALLOC(e->arena, RtType);
    const RtType **copy = ARENA_ALLOC_N(e->arena, const RtType *, nargs ? nargs : 1u);
    for (size_t i = 0; i < nargs; i++) copy[i] = args[i];
    t->kind = RT_TY_NOMINAL;
    t->decl = d;
    t->args = copy;
    t->nargs = nargs;
    return t;
}

size_t rt_sig_param_count(const RtGenericSig *sig) {
    size_t n = 0;
    for (size_t i = 0; sig && i < sig->ndepths; i++) n += sig->params_per_depth[i];
    return n;
}

size_t rt_sig_param_ordinal(const RtGenericSig *sig, unsigned depth, unsigned index) {
    size_t n = index;
    for (size_t i = 0; sig && i < sig->ndepths && i < depth; i++) n += sig->params_per_depth[i];
    return n;
}

bool rt_sig_is_pack(const RtGenericSig *sig, size_t ordinal) { return sig && sig->params && sig->params[ordinal].is_pack; }

bool rt_sig_has_pack(const RtGenericSig *sig) {
    for (size_t i = 0, n = sig && sig->params ? rt_sig_param_count(sig) : 0; i < n; i++)
        if (sig->params[i].is_pack) return true;
    return false;
}

const RtType *rt_type_of_decl(RtEmit *e, const RtDecl *d) {
    size_t n = rt_sig_param_count(&d->sig), k = 0;
    const RtType **args = ARENA_ALLOC_N(e->arena, const RtType *, n ? n : 1u);
    for (unsigned depth = 0; depth < d->sig.ndepths; depth++)
        for (unsigned i = 0; i < d->sig.params_per_depth[depth]; i++, k++) {
            args[k] = rt_type_param(e, depth, i);
            if (!rt_sig_is_pack(&d->sig, k)) continue;
            /* Pack{repeat each T} */
            RtType *each = ARENA_ALLOC(e->arena, RtType), *pack = ARENA_ALLOC(e->arena, RtType);
            const RtType **member = ARENA_ALLOC(e->arena, const RtType *);
            each->kind = RT_TY_PACK_EXPANSION;
            each->result = args[k];
            *member = each;
            pack->kind = RT_TY_PACK;
            pack->args = member;
            pack->nargs = 1;
            args[k] = pack;
        }
    return rt_type_apply(e, d, args, n);
}

const RtType *rt_std_type(RtEmit *e, const char *name) {
    const RtDecl *d = rt_std_decl(e, name);
    return d ? rt_type_apply(e, d, NULL, 0) : NULL;
}

/* A type in the table: a digit is a generic parameter, anything else a standard name. */
static const RtType *row_type(RtEmit *e, const char *text, size_t len) {
    if (len == 1 && text[0] >= '0' && text[0] <= '9') return rt_type_param(e, 0, (unsigned)(text[0] - '0'));
    return rt_std_type(e, arena_copy_bytes(e->arena, text, len));
}

static size_t count_items(const char *list) {
    size_t n = 0;
    for (const char *p = list; p && *p; p++) n += *p == ';';
    return n;
}

/* `p` or the inherited protocol that declares the associated type. */
static const RtDecl *declaring(const RtDecl *p, const char *assoc) {
    for (size_t i = 0; i < p->nassoc; i++)
        if (strcmp(p->assoc_names[i], assoc) == 0) return p;
    for (size_t i = 0; i < p->ninherited; i++) {
        const RtDecl *d = declaring(p->inherited[i], assoc);
        if (d) return d;
    }
    return NULL;
}

static void fill_row(RtEmit *e, RtDecl *d, const StdRow *r) {
    Arena *a = e->arena;
    d->kind = r->kind;
    d->name = r->name;
    d->mangled = r->mangled;
    d->access = RT_ACCESS_PUBLIC;
    d->parent = std_module(e, r->module);
    d->origin = r->layout == K_C ? RT_ORIGIN_C : strcmp(r->module, "__C") == 0 ? RT_ORIGIN_OBJC : RT_ORIGIN_EXTERNAL;
    d->resilient = r->layout == K_RESILIENT;
    if (d->origin == RT_ORIGIN_OBJC) {
        d->is_objc = true;
        d->objc_name = r->name;
    }
    if (r->kind == RT_DECL_PROTOCOL) {
        d->is_error = strcmp(r->name, "Error") == 0;
        d->is_marker = strcmp(r->name, "Sendable") == 0;
        /* library protocols can gain requirements, so a conformance leaves the witness table to the runtime;
         * tests/test_rt_std.c reads this from each protocol's descriptor */
        d->resilient = !d->is_marker;
        size_t n = count_items(r->members), k = 0;
        const char **names = ARENA_ALLOC_N(a, const char *, n ? n : 1u);
        for (const char *p = r->members; *p;) {
            const char *end = strchr(p, ';');
            names[k++] = arena_copy_bytes(a, p, (size_t)(end - p));
            p = end + 1;
        }
        d->assoc_names = names;
        d->nassoc = n;
        n = r->inherited[0] ? 1u : 0u;
        for (const char *p = r->inherited; *p; p++) n += *p == ' ';
        const RtDecl **up = ARENA_ALLOC_N(a, const RtDecl *, n ? n : 1u);
        k = 0;
        for (const char *p = r->inherited; *p;) {
            size_t len = strcspn(p, " ");
            up[k++] = rt_std_decl(e, arena_copy_bytes(a, p, len));
            p += len + (p[len] == ' ');
        }
        d->inherited = up;
        d->ninherited = n;
        n = k = 0;
        for (size_t i = 0; i < NDEMANDS; i++) n += strcmp(kDemands[i].proto, r->name) == 0;
        RtRequirement *reqs = ARENA_ALLOC_N(a, RtRequirement, n ? n : 1u);
        for (size_t i = 0; i < NDEMANDS; i++) {
            if (strcmp(kDemands[i].proto, r->name) != 0) continue;
            RtType *member = ARENA_ALLOC(a, RtType);
            member->kind = RT_TY_ASSOC;
            member->result = rt_type_param(e, 0, 0);
            member->proto = declaring(d, kDemands[i].assoc);
            member->name = kDemands[i].assoc;
            reqs[k].kind = RT_REQ_CONFORMS;
            reqs[k].subject = member;
            reqs[k++].proto = rt_std_decl(e, kDemands[i].conforms);
        }
        d->sig.reqs = reqs;
        d->sig.nreqs = n;
        return;
    }
    size_t np = strlen(r->params), nr = 0;
    if (np) {
        unsigned *per = ARENA_ALLOC(a, unsigned);
        RtRequirement *reqs = ARENA_ALLOC_N(a, RtRequirement, np);
        *per = (unsigned)np;
        for (size_t i = 0; i < np; i++) {
            const char *p = r->params[i] == 'H' ? "Hashable" : r->params[i] == 'E' ? "Error"
                                                             : r->params[i] == 'B' ? "Comparable" : NULL;
            if (!p) continue;
            reqs[nr].kind = RT_REQ_CONFORMS;
            reqs[nr].subject = rt_type_param(e, 0, (unsigned)i);
            reqs[nr++].proto = rt_std_decl(e, p);
        }
        d->sig.params_per_depth = per;
        d->sig.ndepths = 1;
        d->sig.reqs = reqs;
        d->sig.nreqs = nr;
        if (strchr(r->params, 'N')) {
            RtGenericParam *ps = ARENA_ALLOC_N(a, RtGenericParam, np);
            for (size_t i = 0; i < np; i++) ps[i].not_copyable = ps[i].not_escapable = r->params[i] == 'N';
            d->sig.params = ps;
        }
    }
    RtKnownLayout *l = &d->layout;
    l->known = r->layout != K_FROM_FIELDS && r->layout != K_RESILIENT;
    l->size = r->size;
    l->align = r->align;
    l->bitwise_takable = l->known;
    l->pod = r->layout == K_POD || r->layout == K_POINTER || r->layout == K_BOOL || r->layout == K_C;
    if (r->layout == K_POINTER) { l->xi = 1; l->xi_kind = RT_XI_NULL_ONLY; }
    if (r->layout == K_NATIVE) {
        static const uint8_t spare[8] = { 0x07, 0, 0, 0, 0, 0, 0, 0xF0 };
        l->xi = XI_WORD;
        l->xi_kind = RT_XI_POINTER;
        l->spare = spare;
    }
    if (r->layout == K_DATA) {
        static const uint8_t spare[16] = { [15] = 0x30 };
        l->xi = 12;
        l->xi_kind = RT_XI_CALL;
        l->spare = spare;
    }
    if (r->layout == K_REF) { l->xi = XI_WORD; l->xi_kind = RT_XI_POINTER; }
    if (r->layout == K_STRING) { l->xi = XI_WORD; l->xi_kind = RT_XI_STRING; l->xi_offset = 8; }
    if (r->layout == K_BOOL) {
        static const uint8_t spare[1] = { 0xFE };
        l->xi = 254;
        l->xi_kind = RT_XI_BOOL;
        l->spare = spare;
    }
    if (r->layout != K_FROM_FIELDS) return;
    size_t n = count_items(r->members), k = 0;
    if (r->kind == RT_DECL_ENUM) {
        RtCase *cs = ARENA_ALLOC_N(a, RtCase, n ? n : 1u);
        for (const char *p = r->members; *p;) {
            const char *end = strchr(p, ';');
            size_t len = strcspn(p, "(;");
            cs[k].name = arena_copy_bytes(a, p, len);
            if (p[len] == '(') cs[k].payload = row_type(e, p + len + 1, 1);
            k++;
            p = end + 1;
        }
        d->cases = cs;
        d->ncases = n;
    } else {
        RtField *fs = ARENA_ALLOC_N(a, RtField, n ? n : 1u);
        for (const char *p = r->members; *p;) {
            const char *end = strchr(p, ';');
            size_t len = strcspn(p, ":");
            fs[k].name = arena_copy_bytes(a, p, len);
            fs[k].type = row_type(e, p + len + 1, (size_t)(end - p) - len - 1u);
            k++;
            p = end + 1;
        }
        d->fields = fs;
        d->nfields = n;
    }
}

const char *rt_std_name(size_t i) { return i < NSTD ? kStd[i].name : NULL; }

const RtDecl *rt_std_decl(RtEmit *e, const char *name) {
    StdCache *c = std_cache(e);
    for (uint32_t h = name_hash(name); c->slots[h & 255u]; h++) {
        size_t i = c->slots[h & 255u] - 1u;
        if (strcmp(kStd[i].name, name) != 0) continue;
        if (!c->ready[i]) {
            c->ready[i] = true;
            fill_row(e, &c->decls[i], &kStd[i]);
        }
        return &c->decls[i];
    }
    return NULL;
}

/* ---- Operations ---- */

bool rt_protocol_inherits(const RtDecl *p, const RtDecl *from) {
    if (p == from) return true;
    for (size_t i = 0; i < p->ninherited; i++)
        if (rt_protocol_inherits(p->inherited[i], from)) return true;
    return false;
}

bool rt_proto_is_implied(const RtType *t, size_t i) {
    for (size_t k = 0; k < t->nprotos; k++)
        if (k != i && (t->protos[k] == t->protos[i] ? k < i : rt_protocol_inherits(t->protos[k], t->protos[i]))) return true;
    return false;
}

/* Does `p`, or a protocol it inherits, demand that its associated type `name` conforms to `to`? */
static bool demands(const RtDecl *p, const char *name, const RtDecl *to) {
    for (size_t i = 0; i < p->sig.nreqs; i++) {
        const RtRequirement *r = &p->sig.reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->subject->kind == RT_TY_ASSOC && r->subject->result->kind == RT_TY_PARAM &&
            strcmp(r->subject->name, name) == 0 && rt_protocol_inherits(r->proto, to)) return true;
    }
    for (size_t i = 0; i < p->ninherited; i++)
        if (demands(p->inherited[i], name, to)) return true;
    return false;
}

/* The protocols whose demands make base.name conform to `to`, among those that `sig` or their own demands give base. */
bool rt_sig_implies(const RtGenericSig *sig, const RtType *subject, const RtDecl *to) {
    if (subject->kind != RT_TY_ASSOC) return false;
    if (demands(subject->proto, subject->name, to)) return true;
    for (size_t i = 0; sig && i < sig->nreqs; i++)
        if (sig->reqs[i].kind == RT_REQ_CONFORMS && rt_type_equal(sig->reqs[i].subject, subject->result) &&
            demands(sig->reqs[i].proto, subject->name, to)) return true;
    /* T.A.B: A conforms to what its protocol demands */
    const RtDecl *up = subject->result->kind == RT_TY_ASSOC ? subject->result->proto : NULL;
    for (size_t i = 0; up && i < up->sig.nreqs; i++) {
        const RtRequirement *r = &up->sig.reqs[i];
        if (r->kind == RT_REQ_CONFORMS && r->subject->kind == RT_TY_ASSOC && r->subject->result->kind == RT_TY_PARAM &&
            strcmp(r->subject->name, subject->result->name) == 0 && demands(r->proto, subject->name, to)) return true;
    }
    return false;
}

/* What a signature makes of a parameter or member type: of equal ones a concrete type, else the first. */
const RtType *rt_sig_reduced(const RtGenericSig *sig, const RtType *t) {
    for (size_t i = 0; sig && i < sig->nreqs; i++) {
        const RtRequirement *r = &sig->reqs[i];
        if (r->kind != RT_REQ_SAME_TYPE) continue;
        bool open = r->type->kind == RT_TY_PARAM || r->type->kind == RT_TY_ASSOC;
        if (rt_type_equal(open ? r->type : r->subject, t)) return open ? r->subject : r->type;
    }
    return t;
}

static bool list_equal(const RtType *const *a, const RtType *const *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!rt_type_equal(a[i], b[i])) return false;
    return true;
}

static bool same_name(const char *a, const char *b) { return a == b || (a && b && strcmp(a, b) == 0); }

static bool contains_proto(const RtType *t, const RtDecl *p) {
    for (size_t i = 0; i < t->nprotos; i++)
        if (t->protos[i] == p) return true;
    return false;
}

bool rt_type_equal(const RtType *a, const RtType *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
    case RT_TY_NOMINAL:
        return a->decl == b->decl && a->nargs == b->nargs && list_equal(a->args, b->args, a->nargs);
    case RT_TY_OPAQUE:
        return a->decl == b->decl && a->ordinal == b->ordinal && a->nargs == b->nargs &&
               list_equal(a->args, b->args, a->nargs);
    case RT_TY_PARAM: return a->depth == b->depth && a->index == b->index;
    case RT_TY_BUILTIN: return same_name(a->name, b->name);
    case RT_TY_INTEGER: return a->integer == b->integer;
    case RT_TY_PACK: return a->nargs == b->nargs && list_equal(a->args, b->args, a->nargs);
    case RT_TY_ASSOC:
        return a->proto == b->proto && same_name(a->name, b->name) && rt_type_equal(a->result, b->result);
    case RT_TY_PACK_EXPANSION:
    case RT_TY_METATYPE:
    case RT_TY_EXIST_METATYPE: return rt_type_equal(a->result, b->result);
    case RT_TY_TUPLE:
    case RT_TY_FUNC:
        if (a->nelems != b->nelems) return false;
        for (size_t i = 0; i < a->nelems; i++) {
            const RtElem *x = &a->elems[i], *y = &b->elems[i];
            if (!rt_type_equal(x->type, y->type)) return false;
            if (a->kind == RT_TY_TUPLE && !same_name(x->label, y->label)) return false;
            if (x->ownership != y->ownership || x->variadic != y->variadic || x->autoclosure != y->autoclosure ||
                x->isolated != y->isolated || x->sending != y->sending) return false;
        }
        return a->kind == RT_TY_TUPLE ||
               (rt_type_equal(a->result, b->result) && rt_type_equal(a->error, b->error) &&
                rt_type_equal(a->global_actor, b->global_actor) && a->convention == b->convention &&
                a->isolation == b->isolation && a->escaping == b->escaping && a->throws == b->throws &&
                a->async == b->async && a->sendable == b->sendable && a->sending_result == b->sending_result);
    case RT_TY_EXISTENTIAL:
        if (a->nprotos != b->nprotos || a->any_object != b->any_object || a->nconstraints != b->nconstraints ||
            !rt_type_equal(a->superclass, b->superclass)) return false;
        for (size_t i = 0; i < a->nprotos; i++)
            if (!contains_proto(b, a->protos[i])) return false;
        for (size_t i = 0; i < a->nconstraints; i++)
            if (a->constraints[i].kind != b->constraints[i].kind || a->constraints[i].proto != b->constraints[i].proto ||
                !rt_type_equal(a->constraints[i].subject, b->constraints[i].subject) ||
                !rt_type_equal(a->constraints[i].type, b->constraints[i].type)) return false;
        return true;
    }
    return false;
}

/* Calls visit for each parameter in t until it returns true. */
static bool any_param(const RtType *t, bool (*visit)(const RtType *, void *), void *cx) {
    if (!t) return false;
    if (t->kind == RT_TY_PARAM) return visit(t, cx);
    for (size_t i = 0; i < t->nargs; i++)
        if (any_param(t->args[i], visit, cx)) return true;
    for (size_t i = 0; i < t->nelems; i++)
        if (any_param(t->elems[i].type, visit, cx)) return true;
    for (size_t i = 0; i < t->nconstraints; i++)
        if (any_param(t->constraints[i].type, visit, cx)) return true;
    return any_param(t->result, visit, cx) || any_param(t->error, visit, cx) || any_param(t->global_actor, visit, cx) ||
           any_param(t->superclass, visit, cx);
}

typedef struct {
    RtEmit *e;
    const RtGenericSig *sig;
    const RtType *const *args;
    size_t nparams;
    size_t length;      /* of the packs that a pattern uses, SIZE_MAX before the first */
} Subst;

static const RtType *subst(const Subst *s, const RtType *t);

static bool pack_length(const RtType *p, void *cx) {
    Subst *s = (Subst *)cx;
    size_t i = rt_sig_param_ordinal(s->sig, p->depth, p->index);
    if (p->depth >= s->sig->ndepths || i >= s->nparams || !rt_sig_is_pack(s->sig, i)) return false;
    size_t n = s->args[i]->kind == RT_TY_PACK ? s->args[i]->nargs : SIZE_MAX;
    if (n == SIZE_MAX || (s->length != SIZE_MAX && s->length != n)) return !rt_refuse(s->e, "packs of different lengths");
    s->length = n;
    return false;
}

/* The members that the expansion of `pattern` has; `add` appends one. False after a refusal. */
static bool expand(const Subst *outer, const RtType *pattern, bool (*add)(void *, const RtType *), void *cx) {
    Subst s = *outer;
    s.length = SIZE_MAX;
    any_param(pattern, pack_length, &s);
    if (s.e->error) return false;
    if (s.length == SIZE_MAX) return rt_refuse(s.e, "expansion without a pack");
    const RtType **args = ARENA_ALLOC_N(s.e->arena, const RtType *, s.nparams);
    s.args = args;
    for (size_t k = 0; k < s.length; k++) {
        bool open = false;      /* the member is itself `repeat x`: then so is what we make of it */
        for (size_t i = 0; i < s.nparams; i++) {
            const RtType *a = args[i] = outer->args[i];
            if (!rt_sig_is_pack(s.sig, i) || a->kind != RT_TY_PACK || k >= a->nargs) continue;
            args[i] = a->args[k];
            if (args[i]->kind == RT_TY_PACK_EXPANSION) {
                args[i] = args[i]->result;
                open = true;
            }
        }
        const RtType *one = subst(&s, pattern);
        if (!one) return false;
        if (open) {
            RtType *each = ARENA_ALLOC(s.e->arena, RtType);
            each->kind = RT_TY_PACK_EXPANSION;
            each->result = one;
            one = each;
        }
        if (!add(cx, one)) return false;
    }
    return true;
}

typedef struct { Arena *arena; const RtType **v; size_t n, cap; } TypeList;

static bool add_type(void *cx, const RtType *t) {
    TypeList *l = (TypeList *)cx;
    if (l->n == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : 8;
        const RtType **v = ARENA_ALLOC_N(l->arena, const RtType *, cap);
        for (size_t i = 0; i < l->n; i++) v[i] = l->v[i];
        l->v = v;
        l->cap = cap;
    }
    l->v[l->n++] = t;
    return true;
}

static const RtType *subst(const Subst *s, const RtType *t) {
    if (!t || t->kind == RT_TY_BUILTIN || t->kind == RT_TY_INTEGER) return t;
    if (t->kind == RT_TY_PARAM) {
        size_t i = rt_sig_param_ordinal(s->sig, t->depth, t->index);
        return t->depth < s->sig->ndepths && i < s->nparams ? s->args[i] : t;
    }
    if (t->kind == RT_TY_ASSOC) {
        const RtType *same = rt_sig_reduced(s->sig, t);
        if (same != t) return subst(s, same);
        const RtType *base = s->e->member ? subst(s, t->result) : NULL;
        if (base && base->kind != RT_TY_PARAM && base->kind != RT_TY_ASSOC) {
            const RtType *real = s->e->member(s->e->member_cx, base, t->proto, t->name);
            if (real) return real;
        }
    }
    Arena *arena = s->e->arena;
    if (t->kind == RT_TY_PACK_EXPANSION) {
        rt_refuse(s->e, "expansion outside a list");
        return NULL;
    }
    RtType *n = ARENA_ALLOC(arena, RtType);
    *n = *t;
    if (t->nargs) {
        TypeList l = { .arena = arena };
        for (size_t i = 0; i < t->nargs; i++) {
            const RtType *a = t->args[i];
            if (a->kind == RT_TY_PACK_EXPANSION) {
                if (!expand(s, a->result, add_type, &l)) return NULL;
            } else {
                add_type(&l, subst(s, a));
            }
        }
        n->args = l.v;
        n->nargs = l.n;
    }
    if (t->nelems) {
        RtElem *es = NULL;
        size_t cap = 0, count = 0;
        for (size_t i = 0; i < t->nelems; i++) {
            TypeList l = { .arena = arena };
            const RtType *x = t->elems[i].type;
            if (x->kind != RT_TY_PACK_EXPANSION) add_type(&l, subst(s, x));
            else if (!expand(s, x->result, add_type, &l)) return NULL;
            if (count + l.n > cap) {
                cap = (count + l.n) * 2;
                RtElem *v = ARENA_ALLOC_N(arena, RtElem, cap);
                if (count) memcpy(v, es, count * sizeof(*v));
                es = v;
            }
            for (size_t k = 0; k < l.n; k++) {
                es[count] = t->elems[i];
                if (k) es[count].label = NULL;      /* only the first of several members has the label */
                es[count++].type = l.v[k];
            }
        }
        n->elems = es;
        n->nelems = count;
        if (t->kind == RT_TY_TUPLE && count == 1 && !es[0].label && es[0].type && es[0].type->kind != RT_TY_PACK_EXPANSION)
            return es[0].type;
    }
    n->result = subst(s, t->result);
    n->error = subst(s, t->error);
    n->global_actor = subst(s, t->global_actor);
    n->superclass = subst(s, t->superclass);
    if (t->nconstraints) {
        /* the subject is about Self of the existential, only the right side sees the arguments */
        RtRequirement *copy = ARENA_ALLOC_N(arena, RtRequirement, t->nconstraints);
        for (size_t i = 0; i < t->nconstraints; i++) {
            copy[i] = t->constraints[i];
            copy[i].type = subst(s, t->constraints[i].type);
        }
        n->constraints = copy;
    }
    return s->e->error ? NULL : n;
}

const RtType *rt_type_substitute(RtEmit *e, const RtType *t, const RtGenericSig *sig, const RtType *const *args) {
    Subst s = { .e = e, .sig = sig, .args = args, .nparams = rt_sig_param_count(sig), .length = SIZE_MAX };
    return t && s.nparams ? subst(&s, t) : t;
}

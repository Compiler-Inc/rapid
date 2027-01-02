/* c_reader.h: the declarations of a C header, read from the text that clang_import_text leaves. Private to P06.
 *
 * The text is split into declarations and their names once. A declaration is taken apart when somebody asks for it, so
 * the system headers behind a small header cost a scan and no more. What is not understood is CR_BAD with a reason:
 * nothing is left out silently. */
#ifndef RAPIDC_ONE_C_READER_H
#define RAPIDC_ONE_C_READER_H

#include "clang_import.h"
#include "one.h"

typedef enum CrKind {
    CR_BAD = 0, CR_VOID, CR_BOOL, CR_INTEGER, CR_FLOATING, CR_POINTER, CR_BLOCK, CR_FUNCTION, CR_ARRAY, CR_RECORD, CR_ENUM,
    CR_ALIAS,            /* a name made by typedef */
    CR_OBJECT,           /* id, Class, SEL and classes of Objective-C; with one pointer less than written */
    CR_VECTOR            /* __attribute__((ext_vector_type(N))) */
} CrKind;

typedef enum CrNumber {
    CR_CHAR = 0, CR_SCHAR, CR_UCHAR, CR_SHORT, CR_USHORT, CR_INT, CR_UINT, CR_LONG, CR_ULONG, CR_LLONG, CR_ULLONG,
    CR_HALF, CR_FLOAT, CR_DOUBLE, CR_LDOUBLE
} CrNumber;

typedef enum CrNull { CR_NULL_NONE = 0, CR_NULLABLE, CR_NONNULL, CR_NULL_UNSPECIFIED, CR_NULLABLE_RESULT /* only read */ } CrNull;

typedef struct CrType CrType;
typedef struct CrRecord CrRecord;
typedef struct CrEnum CrEnum;
typedef struct CrEntity CrEntity;
typedef struct CrDecl CrDecl;

typedef enum CrErrorKind {          /* `swift_error` */
    CR_ERROR_NOT_SAID = 0, CR_ERROR_NONE, CR_ERROR_NONNULL, CR_ERROR_NULL_RESULT, CR_ERROR_ZERO_RESULT, CR_ERROR_NONZERO_RESULT
} CrErrorKind;
typedef enum CrAsyncKind { CR_ASYNC_NOT_SAID = 0, CR_ASYNC_NONE, CR_ASYNC_ODD } CrAsyncKind;     /* `swift_async`, `swift_async_error` */
typedef enum CrFamily { CR_FAMILY_NOT_SAID = 0, CR_FAMILY_NONE, CR_FAMILY_INIT, CR_FAMILY_RETAINED } CrFamily;   /* RETAINED: alloc, copy, new */

typedef enum CrSend { CR_SEND_NOT_SAID = 0, CR_SENDABLE, CR_NOT_SENDABLE } CrSend;

typedef struct CrAttrs {
    StrView overloadable;          /* the attribute token in the declaration */
    const char *swift_name;        /* as written; NULL: none */
    const char *symbol;            /* __asm("_x"), without the underscore */
    const char *odd;               /* an attribute that may change the import and is not understood */
    uint32_t aligned, introduced, vector_lanes;  /* aligned/vector_lanes: byte align / ext_vector_type(N); introduced: as in OneOptions.min_os */
    bool swift_private, newtype, open, closed, flags, error_domain, packed, unavailable, noreturn, noescape;
    bool returns_nonnull, all_nonnull, retained, not_retained, bridged, weak, swiftcall, enable_if;
    CrSend sendable;
    uint64_t nonnull;              /* bit i: parameter i */
    /* Of Objective-C. */
    const char *swift_bridge, *runtime_name, *async_name;
    const char *actor;             /* the global actor it belongs to; NULL: none is said */
    CrErrorKind error_kind;
    CrAsyncKind async_kind;
    uint8_t async_error_kind;      /* swift_async_error: 0 none, 1 zero_argument, 2 nonzero_argument */
    int async_error_arg;           /* swift_async_error integer parameter argument */
    CrFamily family;               /* NOT_SAID: the selector says it */
    bool designated, restricted, nonisolated;
} CrAttrs;

typedef struct CrParam { StrView name; const CrType *type; } CrParam;

struct CrType {
    CrKind kind;
    CrNumber number;
    bool is_const, is_volatile, is_atomic, noescape, variadic, no_prototype, no_count;
    CrNull null;
    bool null_is_answer;           /* with NULLABLE, `_Nullable_result`: it can be missing also where there is no error */
    CrSend send;                   /* of a parameter or a property that is a block */
    const CrType *to;              /* pointee, element, result, what the alias stands for */
    const CrParam *params;
    uint32_t param_count;
    uint64_t count;                /* ARRAY */
    CrRecord *record;
    CrEnum *tag;
    const CrEntity *alias;
    StrView name;                  /* OBJECT; empty: the type parameter `param` */
    const CrType *const *args;     /* OBJECT: `NSArray<A *>` */
    const StrView *protocols;      /* OBJECT: `id<P, Q>` */
    uint32_t arg_count, protocol_count, param;
    bool is_class;                 /* OBJECT: the name is that of a class */
    bool bare_class;               /* a typedef of the class itself, awaiting the pointer at its use */
    const char *why;               /* BAD */
};

typedef struct CrField {
    StrView name;                  /* empty: a record without a name in it, or space between bit fields */
    const CrType *type;
    bool is_bits;
    uint32_t bits;
    uint64_t offset;               /* in bits */
    CrAttrs attrs;
} CrField;

struct CrRecord {
    StrView tag;                   /* empty: none */
    bool is_union, defined, laid_out, busy;
    CrAttrs attrs;
    CrField *fields;
    uint32_t field_count, pack;
    uint64_t size;
    uint32_t align;
    const char *swift;             /* its name in Swift, kept here by the importer; NULL: not decided, "": none */
    const char *refused;           /* why Swift code does not see it */
    bool seen;
    enum { CR_OBJECTS_UNASKED, CR_NO_OBJECTS, CR_OBJECTS } objects; /* blocks or objects in it or in a record it holds, kept by the importer */
    const char *why;               /* its layout is not known */
    const CrDecl *decl;            /* of the definition */
    const CrEntity *alias;         /* `typedef struct {} X;` */
};

struct CrEnum {
    StrView tag;
    bool defined;
    CrAttrs attrs;
    const CrType *raw;             /* what it is stored as */
    bool fixed;                    /* `: raw` is written */
    bool alone;                    /* nothing is declared with it: `enum { A };` */
    CrEntity **cases;
    uint32_t case_count;
    const CrDecl *decl;
    const CrEntity *alias;
};

typedef enum CrWhat { CR_TYPEDEF = 1, CR_FUNC, CR_VAR, CR_ENUMERATOR, CR_TAG } CrWhat;

typedef struct CrValue {
    bool known, is_bool;
    CrNumber type;                 /* INT to ULLONG, FLOAT, DOUBLE, LDOUBLE */
    uint64_t bits;                 /* integer, sign- or zero-extended */
    double real;
} CrValue;

struct CrEntity {
    CrWhat what;
    StrView name;
    const CrType *type;            /* TAG: RECORD or ENUM */
    CrAttrs attrs;
    const CrDecl *decl;
    bool is_static, is_extern, is_inline, has_body, has_init;
    CrValue value;                 /* ENUMERATOR; VAR with a constant initial value */
    CrEnum *of;                    /* ENUMERATOR */
};

typedef struct CrTypeParam { StrView name; const CrType *bound; } CrTypeParam;      /* bound NULL: id */

/* A method or a property. */
typedef struct CrMember {
    bool is_property, is_static, is_optional;
    bool is_weak, is_unsafe, is_copy, is_resettable, readonly;    /* of a property */
    bool is_retain, is_nonatomic, has_getter, has_setter;         /* these words are written */
    StrView name;                  /* of a property */
    const char *selector;          /* or that of the getter */
    const char *setter;            /* of a property; NULL: readonly */
    const StrView *pieces;         /* of the selector, without colons */
    uint32_t piece_count;
    const CrType *type;            /* the result, or of the property */
    const CrParam *params;
    uint32_t param_count;
    bool variadic;
    CrAttrs attrs;
    const char *why;               /* not understood */
} CrMember;

typedef enum CrObjcKind { CR_OBJC_FORWARD = 1, CR_OBJC_CLASS, CR_OBJC_CATEGORY, CR_OBJC_PROTOCOL, CR_OBJC_IMPORT } CrObjcKind;

typedef struct CrObjc {
    CrObjcKind kind;
    StrView name, category;        /* IMPORT: the module, FORWARD: empty */
    CrAttrs attrs;
    const CrTypeParam *type_params;
    uint32_t type_param_count;
    const CrType *super;           /* NULL: a root class */
    const StrView *protocols;
    uint32_t protocol_count;
    const CrMember *members;
    uint32_t member_count;
} CrObjc;

/* What the pragmas in front of a function say about sums of products: one rounding, one for each, or something else. */
typedef enum CrFloat { CR_FP_FUSED = 0, CR_FP_APART, CR_FP_OTHER } CrFloat;

struct CrDecl {
    StrView text;                  /* up to its `;` or closing brace */
    uint32_t file, first_name;
    bool has_body, nonnull, audited, is_objc;
    CrFloat fp;
    uint8_t state;                 /* 0 not read, 1 being read, 2 read */
    const char *why;               /* not understood */
    CrEntity **entities;           /* tags first, as they come */
    uint32_t entity_count;
    const CrObjc *objc;            /* is_objc: what it says */
    StrView category_of;           /* the class, if it is a category */
};

typedef struct CrReader CrReader;
/* `platform`: as `availability` names it, "ios" or "macos". */
CrReader *cr_open(Arena *arena, const ClangText *text, const char *platform);
void cr_set_arena(CrReader *r, Arena *arena);
uint32_t cr_count(const CrReader *r);
const CrDecl *cr_at(CrReader *r, uint32_t i);                  /* read */
uint32_t cr_in_file(const CrReader *r, uint32_t i);            /* without reading it */
/* The names that the splitter saw in a declaration, `k` from 0 on, also if it is not understood. False: no more. */
bool cr_name_in(const CrReader *r, uint32_t i, uint32_t k, StrView *name);
StrView cr_file(const CrReader *r, uint32_t file);
uint32_t cr_file_count(const CrReader *r);
uint32_t cr_file_named(const CrReader *r, StrView name);       /* UINT32_MAX: none */
/* The declaration of a name, its definition if there is one. Not read yet. */
const CrDecl *cr_find(const CrReader *r, StrView name, bool tag);
/* The definition of a protocol, or a declaration of it if there is none. Not read yet. */
const CrDecl *cr_find_protocol(const CrReader *r, StrView name);
/* What an Objective-C declaration says. NULL: not understood, with d->why. */
const CrObjc *cr_objc(CrReader *r, const CrDecl *d);
bool cr_is_definition(const CrDecl *d);                        /* of a class or a protocol, not `@class A;` */
/* Whether a declaration is a category, and of which class; without reading it. */
bool cr_category(const CrReader *r, uint32_t i, StrView *class);
/* The `#pragma pack` in force where it begins, 0: none. False: it is one that is not understood. */
bool cr_pack(const CrReader *r, const CrDecl *d, uint32_t *pack);
/* All that an ordinary name is declared as, `at` from 0 on; NULL: no more. `*why`: one of them is not understood. */
const CrEntity *cr_next(CrReader *r, StrView name, uint32_t *at, const char **why);
/* What an ordinary name stands for; NULL: nothing, or not understood. */
const CrEntity *cr_entity(CrReader *r, StrView name);
/* Reads the definition of a tag if there is one. False: there is none, or it is not understood. */
bool cr_complete(CrReader *r, CrRecord *record);
/* There is a definition, and it is not understood. */
bool cr_unread(CrReader *r, CrRecord *record);
bool cr_complete_enum(CrReader *r, CrEnum *e);
/* Without aliases. */
const CrType *cr_plain(const CrType *t);
static inline bool cr_is_function_pointer(const CrType *t) {
    const CrType *p = cr_plain(t);
    return p->kind == CR_POINTER && cr_plain(p->to)->kind == CR_FUNCTION;
}
bool cr_layout(CrReader *r, const CrType *t, uint64_t *size, uint32_t *align);
bool cr_is_signed(CrNumber n);
typedef struct CrConstant {
    CrValue value;
    const CrType *shown;           /* the type of a cast; NULL: that of the value */
    const char *text;              /* the literal of a string as written; NULL: a number */
} CrConstant;
/* The value of a macro without arguments, by the rules of the stock importer. False: it becomes no constant, or `*odd`
 * is set: it is not known whether it does. */
bool cr_macro(CrReader *r, const ClangMacro *m, CrConstant *out, bool *odd);

#endif /* RAPIDC_ONE_C_READER_H */

/* dcl_headers_int.h: what dcl_headers.c (C), dcl_header_objc.c (Objective-C) and dcl_header_names.c (its names) share:
 * the interface text of a header while it is written. */
#ifndef RAPIDC_ONE_DCL_HEADERS_INT_H
#define RAPIDC_ONE_DCL_HEADERS_INT_H

#include "c_reader.h"
#include "dcl_in.h"

#include "../sdk/sdk_image.h"

typedef struct HeaderFact {
    SdkForeign f;
    DclReach reach;
    const CrEntity *entity;                  /* of functions and variables */
    StrView overload_text;                   /* inline definition under its own name */
    const char *open;                        /* of a class or a category: why a member is missing; NULL: none is */
    bool shared;                             /* field of a union, or promoted from an anonymous union inside a struct */
} HeaderFact;

typedef struct FactSlot { const AstDecl *ast; const HeaderFact *fact; } FactSlot;
typedef struct CNameSlot { StrView name; const AstDecl *ast; } CNameSlot;
typedef struct HeaderOverloads { StrView name; ONE_VEC(StrView) symbols; } HeaderOverloads;

typedef struct LeftOut { StrView name; const char *why; } LeftOut;

typedef struct HeaderProp {
    const char *outer;                       /* NULL for global */
    const char *name;                        /* Swift property name */
    bool is_static;
    bool get_self_ptr;
    bool set_self_ptr;
    const CrEntity *getter;
    const CrEntity *setter;
} HeaderProp;

typedef struct Header {
    OneCx *cx;
    Arena *arena;
    CrReader *reader;
    const ClangText *text;
    SdkImage *sdk;                           /* NULL: nothing is known about the types of the SDK */
    bool is_underlying;                      /* -import-underlying-module: Clang part of the module being compiled */
    const char *skip_header;                 /* generated <Module>-Swift.h skipped while reading the Clang module */
    bool *project;                           /* by file: ours, not the SDK's */
    const char **owners;                     /* by file: owning user C module when not ours and not SDK */
    OneText out;
    ONE_VEC(const HeaderFact *) facts;       /* one for each declaration in `out`, in order; NULL: nothing to say */
    const char *open;                        /* the first thing that is missing in `out` */
    ONE_VEC(LeftOut) left;                   /* C names, one entry or more for each thing that is missing */
    uint32_t *left_slots, left_cap;          /* index + 1, by name */
    FactSlot *slots;                         /* by syntax tree */
    CNameSlot *c_names;                      /* functions and variables */
    ONE_VEC(HeaderOverloads) overloads;       /* static functions with a shared C name */
    StrView *classes;                        /* names that the runtime has for classes; `cap` slots */
    uint32_t cap;
    struct ObjcIndex *objc;                  /* dcl_header_objc.c */
    ONE_VEC(const char *) imports;           /* modules of the SDK that `out` names */
    ONE_VEC(HeaderProp) props;               /* C functions with swift_name("getter:..." / "setter:...") */
} Header;

/* One declaration that is being written: it goes into the text only when all of it is understood. */
typedef struct Draft {
    Header *h;
    OneText text;
    ONE_VEC(const HeaderFact *) facts;
    const char *why;
} Draft;

typedef enum Place {
    AT_PARAM, AT_RESULT, AT_PROPERTY,
    AT_REFERENCE,                            /* a property that is weak or unowned: an object stays the object it is */
    AT_STORAGE, AT_ALIAS,
    AT_ELEMENT,                              /* of an array of Objective-C that becomes one of Swift */
    AT_ARGUMENT,                             /* of a class with type parameters */
    AT_INSIDE,                               /* behind a pointer, in an array */
    AT_C_FUNCTION,                           /* of a C function pointer */
    AT_BLOCK                                 /* of a block that is converted to a Swift function */
} Place;

bool hd_no(Draft *d, const char *why);                         /* the first reason stays; false */
HeaderFact *hd_fact(Draft *d, SdkForeignKind kind, StrView c_name, DclReach reach);
void hd_nothing(Draft *d);
HeaderFact *hd_open_fact(Draft *d);                            /* for `open` alone */
void hd_leave_out(Header *h, StrView name, const char *why);
bool hd_finish(Draft *d, StrView name);
bool hd_is_reserved(StrView s);                                /* cannot be a name without backticks */
const char *hd_quoted(Arena *arena, StrView name);
const char *hd_quoted_parameter(Arena *arena, StrView name);
const char *hd_quoted_member(Arena *arena, const char *name);
const char *hd_c_type(Header *h, const CrType *t);
CrNull hd_null_of(const CrType *t);
bool hd_converts(Place at);
bool hd_is_project(const Header *h, const CrDecl *decl);
bool hd_is_newer(const Header *h, const CrAttrs *a);           /* stock lets it be used behind `#available` */
extern const char hd_newer[], hd_hidden[];                     /* hidden: Swift is not meant to see it, nothing is missing */
bool hd_is_bool_alias(const CrType *t);
bool hd_is_noescape_block(const CrType *t);
bool hd_type(Draft *d, OneText *out, const CrType *t, Place at);

/* ---- dcl_header_objc.c ---- */

/* In front of a member that a class has from a protocol: the stock compiler does not print these. */
#define HD_MIRRORED "/* of a protocol */ "
/* What an enum of C with cases conforms to; stock's interface does not write it. */
#define HD_NATURAL "/* of its kind */ Hashable, Equatable, RawRepresentable, "

void hd_add_objc(Header *h, const CrDecl *d);
bool hd_object(Draft *d, OneText *out, const CrType *t, Place at);             /* without the mark for null */
bool hd_is_error_out(const CrType *t);          /* `NSError **` */
bool hd_object_pointer(Draft *d, OneText *out, const CrType *to, Place at);    /* `NSError **`; likewise */
/* Whether Swift sees another type than the class in a place that converts. */
bool hd_is_bridged(Draft *d, const CrType *object);
/* The declaration of the SDK of one of these kinds (a bit for each SdkForeignKind) with that C name. */
SdkDeclId hd_sdk_find(Header *h, StrView c_name, uint32_t kinds);
const char *hd_sdk_path(Header *h, SdkDeclId id);              /* "UIKit.UIView.ContentMode" */

/* ---- dcl_header_names.c ---- */

typedef struct HdNameSet { StrView *slots; uint32_t cap, count; } HdNameSet;
bool hd_set_has(const HdNameSet *s, StrView name);
void hd_set_add(Arena *arena, HdNameSet *s, StrView name);

typedef enum HdInit { HD_NO_INIT = 0, HD_DESIGNATED, HD_CONVENIENCE, HD_FACTORY } HdInit;

typedef struct HdName {
    StrView base, *labels;                   /* of the parameters that Swift sees; an empty one is `_` */
    uint32_t label_count;
    HdInit init;
    bool has_error, error_stays;             /* its parameter stays, as `()` */
    bool has_handler, handler_throws;
    bool is_empty_label;                     /* `initForReading`: one label, and nothing for it */
    uint32_t error_at, handler_at, handler_error;
    CrErrorKind error;
} HdName;

/* A class or a protocol with what is above it. */
typedef struct HdOwner {
    StrView c_name;
    bool is_protocol;
    const CrDecl *decl;                      /* its definition; NULL: only the SDK has it */
    ONE_VEC(const CrDecl *) above;           /* itself, its superclasses, the protocols of all of them */
    ONE_VEC(const CrDecl *) categories;      /* of all of them */
    ONE_VEC(SdkDeclId) sdk;                  /* what of these the SDK describes */
    HdNameSet *properties[2];                /* made when they are needed; [1]: of the class itself */
    uint8_t marks_designated;                /* 0 not asked, 1 no, 2 yes */
} HdOwner;

HdOwner *hd_owner(Header *h, StrView c_name, bool is_protocol);
/* The method of an instance that `o` has, also from above; NULL: none. `*own`: `o` itself or a category of it declares it. */
const CrMember *hd_method_of(Header *h, const HdOwner *o, const char *selector, bool *own);
/* The declarations of categories of that class. */
uint32_t hd_categories(Header *h, StrView class, const CrDecl *const **out);
/* `async`: the form of a method with a completion handler that Swift awaits; false if there is none. */
bool hd_method_name(Draft *d, HdOwner *owner, const CrMember *m, bool async, HdName *out);
bool hd_property_name(Draft *d, HdOwner *owner, const CrMember *m, StrView *out);
bool hd_is_init(const CrMember *m);
/* Whether the SDK gives Swift this member of a protocol of its own. */
bool hd_sdk_shows(Header *h, const CrDecl *protocol, const CrMember *m);
bool hd_overrides(Header *h, const HdOwner *owner, const CrMember *m);         /* a member of a superclass */
/* What a caller may leave out; NULL: nothing. */
const char *hd_default(Header *h, const CrMember *m, uint32_t i, const HdName *name, StrView label);

#endif /* RAPIDC_ONE_DCL_HEADERS_INT_H */

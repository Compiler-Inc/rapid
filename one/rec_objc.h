/*
 * rec_objc.h: what Objective-C sees of Swift classes and protocols. For the files that write records, and for lowering,
 * which needs the same selectors.
 *
 *   rec_objc_name.c       names of protocols, selectors
 *   rec_objc_type.c       type encodings, property attributes
 *   rec_objc.c            texts, lists, selector, class and protocol references; collecting the members of a type
 *   rec_objc_check.c      members that should have been marked
 *   rec_objc_class.c      class data, metaclass, class list
 *   rec_objc_protocol.c   protocol records
 *   rec_objc_category.c   extensions
 */
#ifndef RAPIDC_ONE_REC_OBJC_H
#define RAPIDC_ONE_REC_OBJC_H

#include "em.h"

#if defined(__has_include)
#if __has_include("sdk_image.h")
#include "sdk_image.h"
#define REC_HAS_SDK_IMAGE 1
#endif
#endif

#define rec_objc_refuse(cx, why, loc, ...) one_refuse((cx), ONE_DATA, (why), ONE_CAP_OBJC_CLASSES, (loc), __VA_ARGS__)

/* The requirements of the Objective-C protocols of a type, found by name. Many members have to ask for theirs. */
typedef struct ObjcWanted {
    const Dcl *type;                 /* NULL: not made, each member asks every protocol */
    ONE_VEC(struct ObjcWant { const DclConf *conf; const Dcl *requirement; uint32_t next; }) items;
    uint32_t *heads, cap;
} ObjcWanted;
bool objc_wanted(OneCx *cx, const Dcl *type, ObjcWanted *out);       /* false: not known */

/* A table from declarations to numbers, all 0 at first. */
typedef struct ObjcMap {
    struct ObjcSlot { const Dcl *key; uint32_t value; } *slots;
    uint32_t cap, filled;
} ObjcMap;
uint32_t *objc_map_at(OneCx *cx, ObjcMap *map, const Dcl *key);      /* good until the next call */

/* ---- Names: NULL means "not known", the caller refuses ---- */

const char *objc_class_name(OneCx *cx, const Dcl *cls);              /* "NSObject", "_TtC1M1A" */
const char *objc_generic_label(OneCx *cx, const Dcl *cls);           /* "_TtC1M1B": what its records are called; no class has it */
const char *objc_protocol_name(OneCx *cx, const Dcl *proto);         /* "NSCopying", "_TtP1M1P_" */
/* Of a function, init or accessor that Objective-C can see, imported ones included. */
const char *objc_selector(OneCx *cx, const Dcl *func);
const char *objc_selector_in(OneCx *cx, const Dcl *func, const ObjcWanted *wanted);   /* the same; `wanted` may be NULL */
const char *objc_property_name(OneCx *cx, const Dcl *var, const ObjcWanted *wanted);
bool objc_is_seen(const Dcl *d);                                       /* marked, itself or its property */
/* The declaration that gives `d` its Objective-C name because `d` overrides or satisfies it. False: not known. */
bool objc_source_of_name(OneCx *cx, const Dcl *d, const ObjcWanted *wanted, const Dcl **out);
bool objc_takes_nothing(const Dcl *f, const DclParam *params, uint32_t count);   /* an init whose one parameter is `()` */
const char *objc_attribute(OneCx *cx, const Dcl *d, const char *name);   /* argument of the attribute, "" without, or NULL */

/* ---- Types ---- */

typedef struct ObjcValue {
    uint32_t size;
    bool object;                 /* a reference that is retained and released as it is */
    bool same;                   /* Swift holds the value in the same form */
} ObjcValue;
/* How much a text says. NAMED: names of classes, as in properties and ivars. FULL: the signatures of blocks too. */
typedef enum ObjcForm { OBJC_SHORT = 0, OBJC_NAMED, OBJC_FULL } ObjcForm;
/* Adds the encoding of a value of type `t`, which `of` has or takes. `of` NULL: no declaration. */
bool objc_encode(OneCx *cx, const Dcl *of, const Ty *t, ObjcForm form, OneText *out, ObjcValue *value);
/* What _ObjectiveCBridgeable turns the type into, and its RawRepresentable.RawValue. NULL: it has none. */
const Ty *objc_bridged(OneCx *cx, const Ty *t);
const Ty *objc_raw_value(OneCx *cx, const Ty *t);
/* The encoding of a type in the signature of a block, for the block descriptor. False: refused, with the reason. */
bool objc_type_text(OneCx *cx, OneText *out, const Ty *lowered);
/* `extended` may be NULL. A protocol writes the completion handler of an async method without its signature. */
bool objc_method_types(OneCx *cx, const Dcl *func, bool in_protocol, const char **types, const char **extended);
const char *objc_property_attributes(OneCx *cx, const Dcl *var);
bool objc_indexed_by_number(OneCx *cx, const Ty *index, bool *by_number);   /* false: neither a number nor an object */

/* ---- Members ---- */

typedef struct ObjcMethod { const char *selector, *types, *extended, *imp; } ObjcMethod;   /* imp NULL: none */
typedef struct ObjcProperty { const char *name, *attributes; } ObjcProperty;
typedef ONE_VEC(ObjcMethod) ObjcMethods;
typedef ONE_VEC(ObjcProperty) ObjcProperties;
typedef ONE_VEC(const Dcl *) ObjcProtocols;
typedef struct ObjcMembers {
    ObjcMethods methods[2], optional[2];                             /* 0: of instances, 1: of the class */
    ObjcProperties properties[2];
    ObjcProtocols protocols;
} ObjcMembers;
/* Refuses a member without a mark that Objective-C sees all the same: a record without it would be wrong. */
bool objc_check_unmarked(OneCx *cx, const Dcl *body, const Dcl *member, const ObjcWanted *wanted);
/* What the body of a class, an extension or a protocol itself declares. `wanted` of its type; NULL for a protocol. */
bool objc_collect(OneCx *cx, const Dcl *body, const ObjcWanted *wanted, ObjcMembers *out);
/* Protocols that this body states, Objective-C ones only; those behind a Swift protocol too. */
bool objc_stated_protocols(OneCx *cx, const Dcl *body, ObjcProtocols *out);
bool objc_has_objc_root(OneCx *cx, const Dcl *cls, bool *yes);       /* false: not known */
bool objc_is_objc_protocol(OneCx *cx, const Dcl *proto);

/* ---- Writing. Symbols come and go without the leading underscore of the object format ---- */

typedef struct ObjcOut {
    EmModule *em;
    OneCx *cx;
    MeBuilder *me;
    int names, types, class_names;   /* texts */
    int metaclasses;                 /* __data */
    int data, constants;             /* __objc_data, __objc_const */
} ObjcOut;
typedef enum ObjcSeen { OBJC_PRIVATE = 0, OBJC_HIDDEN, OBJC_PUBLIC, OBJC_WEAK } ObjcSeen;
ObjcOut objc_out(EmModule *em);
const char *objc_text(ObjcOut *o, int section, const char *text);    /* its symbol; one copy for each text */
const char *objc_free_symbol(ObjcOut *o, const char *symbol);         /* with a number if it is taken; private ones only */
uint32_t objc_start(ObjcOut *o, int section, const char *symbol, ObjcSeen seen);
bool objc_end(ObjcOut *o, int section, uint32_t start, const char *symbol);
void objc_pointer(ObjcOut *o, int section, const char *symbol);      /* NULL: 0 */
/* Each gives the symbol of the list, a private one by objc_free_symbol; NULL for an empty one. Texts and what the entries
 * point to are written first. */
const char *objc_write_methods(ObjcOut *o, const char *symbol, const ObjcMethods *list, ObjcSeen seen);
const char *objc_write_properties(ObjcOut *o, const char *symbol, const ObjcProperties *list, ObjcSeen seen);
bool objc_write_protocol_list(ObjcOut *o, const char *symbol, const ObjcProtocols *list, ObjcSeen seen, const char **out);
const char *objc_write_protocol(ObjcOut *o, const Dcl *proto, SrcLoc loc);   /* the record, once; NULL after a refusal */
bool objc_finish(ObjcOut *o);

/* What the metadata of a class says to Objective-C. A generic class has all of it in one record, `data`. */
typedef struct ObjcClass {
    const char *data;                /* the class data; the metadata holds its address + 2 */
    const char *metaclass;           /* first word of the metadata */
    const char *superclass;          /* second word */
    const char *destroyer;           /* a function that its method list names and that still has to be written, or NULL */
} ObjcClass;
/* Writes class data, metaclass and class list entry of a class of this file; for whoever writes its metadata. */
bool rec_objc_class(EmModule *em, const Dcl *cls, ObjcClass *out);
/* One category for each extension of this file that Objective-C can see. */
bool rec_objc_categories(EmModule *em);
/* A record for each @objc protocol of this file, used or not. */
bool rec_objc_protocols(EmModule *em);

#endif /* RAPIDC_ONE_REC_OBJC_H */

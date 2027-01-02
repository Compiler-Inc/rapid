/*
 * dcl.h: one record for every declaration, whatever it comes from: this file, another file of the module, an imported
 * module, the SDK, a C or Objective-C header, or made by the compiler (derived members, implicit accessors).
 *
 * A Dcl is a thin handle on an AstDecl. Same declaration, same pointer. Everything else is a question to the
 * functions below, answered on first use and remembered. They never guess and never refuse: they answer "not known"
 * (TY_UNKNOWN, NULL or false as stated), and the caller refuses. dcl_why gives the reason.
 *
 * `var a, b` and `case a, b` give one Dcl per name.
 *
 * Every type in an answer is formal and reduced under the signature of the declaration it was asked about (ty.h).
 * Everything here lives as long as the module (one.h).
 */
#ifndef RAPIDC_ONE_DCL_H
#define RAPIDC_ONE_DCL_H

#include "ty.h"

#ifdef __cplusplus
extern "C" {
#endif

struct SdkForeign;   /* sdk_image.h */
struct TtBody;       /* tt.h */

typedef struct DclList {
    const Dcl *const *items;
    uint32_t count;
} DclList;

typedef enum DclKind {
    DCL_MODULE = 0,
    DCL_STRUCT, DCL_ENUM, DCL_CLASS, DCL_ACTOR, DCL_PROTOCOL,
    DCL_EXTENSION, DCL_TYPEALIAS, DCL_ASSOC,
    DCL_FUNC, DCL_INIT, DCL_DEINIT,
    DCL_VAR,            /* var and let: global, static, member or local */
    DCL_SUBSCRIPT,
    DCL_CASE,
    DCL_ACCESSOR,       /* of a DCL_VAR or DCL_SUBSCRIPT, which is its parent */
    DCL_PARAM,          /* parameter of a function, subscript or closure, `self` included */
    DCL_OPERATOR, DCL_PRECEDENCE, DCL_MACRO,
    DCL_KIND_COUNT
} DclKind;

typedef enum DclAcc {
    DCL_GET = 0, DCL_SET, DCL_MODIFY, DCL_READ, DCL_WILL_SET, DCL_DID_SET, DCL_INIT_ACC,
    DCL_ADDRESS, DCL_MUT_ADDRESS, DCL_BORROW, DCL_MUTATE,
    DCL_ACC_COUNT
} DclAcc;

typedef enum DclAccess {
    DCL_PRIVATE = 0, DCL_FILEPRIVATE, DCL_INTERNAL, DCL_PACKAGE, DCL_PUBLIC, DCL_OPEN
} DclAccess;

/* How code of this file reaches the entity. */
typedef enum DclReach {
    DCL_HERE = 0,       /* this object defines it */
    DCL_SIBLING,        /* another file of the module defines it */
    DCL_EXTERNAL,       /* a library exports a symbol */
    DCL_CLIENT,         /* no symbol: we compile the body from the library's interface, as a shared hidden function */
    DCL_BACK_DEPLOY,    /* a symbol from some system version on, the interface body before it */
    DCL_OBJC,           /* through the Objective-C runtime */
    DCL_C,              /* C function, global or constant */
    DCL_INLINE_C,       /* static inline in a header: we compile the C body as a shared hidden function (cbody.h) */
    DCL_NOWHERE,        /* exists for the checker only (macros, unavailable) */
    DCL_REACH_UNKNOWN
} DclReach;

enum {
    DCL_F_STATIC      = 1u << 0,   /* static or class */
    /* Written, or implied: no override is possible and there is no vtable slot. Also every `let`, `_x` of a wrapped
     * property, the storage of a lazy one, and members of a final class except its inits, which have a slot. */
    DCL_F_FINAL       = 1u << 1,
    DCL_F_OVERRIDE    = 1u << 2,
    DCL_F_MUTATING    = 1u << 3,
    DCL_F_CONSUMING   = 1u << 4,
    DCL_F_BORROWING   = 1u << 5,
    DCL_F_LET         = 1u << 6,
    DCL_F_IMPLICIT    = 1u << 7,   /* made by the compiler */
    DCL_F_OBJC        = 1u << 8,   /* visible to Objective-C, written or inferred */
    DCL_F_DYNAMIC     = 1u << 9,   /* always called through Objective-C */
    DCL_F_OPTIONAL    = 1u << 10,  /* optional requirement of an @objc protocol */
    DCL_F_REQUIRED    = 1u << 11,
    DCL_F_CONVENIENCE = 1u << 12,
    DCL_F_FAILABLE    = 1u << 13,
    DCL_F_IUO         = 1u << 14,  /* declared with `!`, also `init!` */
    DCL_F_INDIRECT    = 1u << 15,
    DCL_F_FROZEN      = 1u << 16,
    DCL_F_RESILIENT   = 1u << 17,  /* the layout may change under us: ask the runtime */
    DCL_F_TRANSPARENT = 1u << 18,
    DCL_F_INLINABLE   = 1u << 19,  /* a body is available */
    DCL_F_UNAVAILABLE = 1u << 20,
    DCL_F_MARKER      = 1u << 21,  /* protocol without witness table */
    DCL_F_CLASS_BOUND = 1u << 22,  /* protocol */
    DCL_F_DEFAULT_ACTOR = 1u << 23,
    DCL_F_MAIN        = 1u << 24,  /* @main type */
    DCL_F_NONCOPYABLE = 1u << 25,
    DCL_F_LAZY        = 1u << 26,
    DCL_F_ASYNC       = 1u << 27,
    DCL_F_THROWS      = 1u << 28,
    DCL_F_RAW_LAYOUT  = 1u << 29,  /* @_rawLayout: memory without fields that never moves; see dcl_raw_layout */
    DCL_F_ISOLATED_DEINIT = 1u << 30,
};
#define DCL_F_NONESCAPABLE (1u << 31)  /* `~Escapable` on a type; an enum constant has to fit an int */

struct Dcl {
    DclKind kind;
    uint32_t flags;                /* DCL_F_* */
    DclAccess access;              /* effective: what contains it is taken into account */
    StrView name;                  /* base name; "init", "deinit", "subscript"; the operator; "" for an extension */
    const Dcl *parent;             /* what contains it in the source; NULL for a module only */
    const AstDecl *ast;            /* NULL for modules, parameters and most implicit declarations */
    uint32_t sub;                  /* binding or case element of `ast`; number of a DCL_PARAM (self: UINT32_MAX) */
    DclAcc acc;                    /* DCL_ACCESSOR */
    const AstAccessor *acc_ast;    /* its body, NULL if implicit or not written */
    uint32_t file;                 /* source declarations: file of the module, else UINT32_MAX */
    uint32_t image, image_id;      /* imported declarations: which image, and the id there; else 0, 0 */
    SrcLoc loc;
    uint32_t id;                   /* dense: index for side tables */
};

typedef struct DclTable DclTable;
DclTable *dcl_table_new(Arena *arena);

/* ---- Bringing declarations in. Done for all files before the first worker starts, in the order of expand.h. ---- */

/* `#if canImport(path, _version: version)`: `path` is dotted, `version` NULL for any, `underlying` for _underlyingVersion.
 * A module that states no version counts as new enough. Works before the images are opened. False: not known. */
bool dcl_can_import(OneCx *cx, StrView path, const char *version, bool underlying, bool *out);
/* "Module.Type" of the `#externalMacro` behind a macro. NULL: not known. */
const char *dcl_macro_impl(OneCx *cx, const Dcl *macro);
bool dcl_open_images(OneCx *cx);           /* the SDK image and the images of other modules named in the options */
bool dcl_add_headers(OneCx *cx);           /* bridging header and module maps */
bool dcl_add_underlying_module(OneCx *cx); /* -import-underlying-module: Clang module matching module_name */
/* First the names: types with what they contain, extensions, imports, operators, macros. Attributes can be looked up
 * after this, members and types of values not yet. */
bool dcl_add_names(OneCx *cx, SourceFile *file, uint32_t index);
/* Then the members and globals, when expansion has added its own. A tree with a `#if` left in it is a BUG. */
bool dcl_add_members(OneCx *cx, SourceFile *file, uint32_t index);
/* Both, for tests and `decls { }` blocks. */
bool dcl_add_source(OneCx *cx, SourceFile *file, uint32_t index);
/* For tests without an SDK image: library modules written as source, tests/one/prelude.swift. A line `// module: Name`
 * starts a module; several parts may add to one. False with *why. */
bool dcl_add_prelude(OneCx *cx, const char *text, size_t length, const char **why);
/* Works out the types of all bindings without annotation that other files can see (tq_infer_binding). Last step before
 * the workers start: afterwards each would do it again for itself. */
bool dcl_infer_all(OneCx *cx);
/* To be asked last. Names for which the stock compiler takes one type or another, depending on the order of its work,
 * refuse the file here. */
bool dcl_names_hold(OneCx *cx);
/* A member made by expansion or derivation, put into a type or extension whose members are entered already. The one Dcl
 * for it: the checker looks it up like a written one and makes none of its own. */
const Dcl *dcl_add_member(OneCx *cx, const Dcl *type_or_ext, const AstDecl *member, uint32_t sub);
const Dcl *dcl_of_ast(OneCx *cx, const AstDecl *decl, uint32_t sub);
/* A declaration inside a body. Asked again for the same (decl, sub) it gives the same record. */
const Dcl *dcl_add_local(OneCx *cx, const AstDecl *decl, uint32_t sub, const Dcl *parent);
/* The type of a variable from dcl_add_local that has none written: the checker of the body found it. */
void dcl_give_local_type(OneCx *cx, const Dcl *d, const Ty *type);
/* An implicit member. `like` gives name, kind and flags; `type` its interface type. */
const Dcl *dcl_add_implicit(OneCx *cx, const Dcl *like, const Ty *type);
/* dcl_add_fact, for declarations inside a body of the text form: see "Parameters" below. */
/* What lies behind the `some` results of `owner`, for `opaque` lines of the text forms: dcl_opaque_underlying answers
 * with these types. False: `owner` does not have `count` opaque results. */
bool dcl_set_opaque(OneCx *cx, const Dcl *owner, const Ty *const *types, uint32_t count);

/* ---- Finding ---- */

const Dcl *dcl_this_module(OneCx *cx);
const Dcl *dcl_module(OneCx *cx, StrView name);
/* "Swift", "Dictionary.Index". NULL if there is none. */
const Dcl *dcl_find_type(OneCx *cx, const char *module, const char *path);
/* A type of this module that the file of `at` sees, NULL: the current file. Other files may have private ones of that name. */
const Dcl *dcl_find_type_seen(OneCx *cx, const char *path, const Dcl *at);
/* "Swift", "Array", "append(_:)"; type NULL or "" for a global. A member that `module` adds to a type of another module:
 * the type in full, "Swift.Double". `type_text` picks among overloads by interface type as
 * ty_print writes it, NULL if there is only one. In a protocol
 * its own requirement goes before members of extensions. NULL if there is none or more than one. */
const Dcl *dcl_find(OneCx *cx, const char *module, const char *type, const char *full_name, const char *type_text);

/* ---- Declarations that the language itself refers to ----
 * The only ones that C code may name. X(id, module, name) for types and protocols; X(id, module, type, full name, type
 * text) for functions, properties and requirements, "" for a global, NULL for the only one of that name. Whoever needs
 * another one adds a line; nobody calls dcl_find with a string of his own outside tests. A unit test looks every line
 * up in the SDK image, so a name that changes with an SDK is found there and not in a program. */
#define DCL_KNOWN_TYPES(X) \
    X(INT, "Swift", "Int") X(UINT, "Swift", "UInt") X(INT8, "Swift", "Int8") X(UINT8, "Swift", "UInt8") \
    X(INT16, "Swift", "Int16") X(UINT16, "Swift", "UInt16") X(INT32, "Swift", "Int32") \
    X(UINT32, "Swift", "UInt32") X(INT64, "Swift", "Int64") X(UINT64, "Swift", "UInt64") \
    X(INT128, "Swift", "Int128") X(UINT128, "Swift", "UInt128") \
    X(BOOL, "Swift", "Bool") X(FLOAT, "Swift", "Float") X(DOUBLE, "Swift", "Double") \
    X(STRING, "Swift", "String") X(SUBSTRING, "Swift", "Substring") X(CHARACTER, "Swift", "Character") \
    X(STATIC_STRING, "Swift", "StaticString") X(NEVER, "Swift", "Never") X(OPTIONAL, "Swift", "Optional") \
    X(ARRAY, "Swift", "Array") X(DICTIONARY, "Swift", "Dictionary") X(SET, "Swift", "Set") \
    X(REPEATED, "Swift", "Repeated") X(STRIDE_TO, "Swift", "StrideTo") \
    X(RANGE, "Swift", "Range") X(LAZY_MAP, "Swift", "LazyMapSequence") \
    X(LAZY_FILTER, "Swift", "LazyFilterSequence") \
    X(ANY_COLLECTION, "Swift", "AnyCollection") \
    X(ANY_SEQUENCE, "Swift", "AnySequence") X(LAZY_SEQUENCE, "Swift", "LazySequence") \
    X(INDEXING_ITERATOR, "Swift", "IndexingIterator") \
    X(RESULT, "Swift", "Result") X(ERROR, "Swift", "Error") X(ANY_HASHABLE, "Swift", "AnyHashable") \
    X(HASHER, "Swift", "Hasher") \
    X(EQUATABLE, "Swift", "Equatable") X(HASHABLE, "Swift", "Hashable") X(COMPARABLE, "Swift", "Comparable") \
    X(ENCODABLE, "Swift", "Encodable") X(DECODABLE, "Swift", "Decodable") X(CODING_KEY, "Swift", "CodingKey") \
    X(RAW_REPRESENTABLE, "Swift", "RawRepresentable") X(CASE_ITERABLE, "Swift", "CaseIterable") \
    X(SEQUENCE, "Swift", "Sequence") X(ITERATOR, "Swift", "IteratorProtocol") X(COLLECTION, "Swift", "Collection") \
    X(BIDIRECTIONAL_COLLECTION, "Swift", "BidirectionalCollection") \
    X(BY_NIL, "Swift", "ExpressibleByNilLiteral") X(BY_INTEGER, "Swift", "ExpressibleByIntegerLiteral") \
    X(BY_FLOAT, "Swift", "ExpressibleByFloatLiteral") X(BY_BOOL, "Swift", "ExpressibleByBooleanLiteral") \
    X(BY_SCALAR, "Swift", "ExpressibleByUnicodeScalarLiteral") \
    X(BY_CLUSTER, "Swift", "ExpressibleByExtendedGraphemeClusterLiteral") \
    X(BY_STRING, "Swift", "ExpressibleByStringLiteral") \
    X(BY_INTERPOLATION, "Swift", "ExpressibleByStringInterpolation") \
    X(BY_ARRAY, "Swift", "ExpressibleByArrayLiteral") X(BY_DICTIONARY, "Swift", "ExpressibleByDictionaryLiteral") \
    X(BUILTIN_INTEGER, "Swift", "_ExpressibleByBuiltinIntegerLiteral") \
    X(BUILTIN_FLOAT, "Swift", "_ExpressibleByBuiltinFloatLiteral") \
    X(BUILTIN_BOOL, "Swift", "_ExpressibleByBuiltinBooleanLiteral") \
    X(BUILTIN_SCALAR, "Swift", "_ExpressibleByBuiltinUnicodeScalarLiteral") \
    X(BUILTIN_CLUSTER, "Swift", "_ExpressibleByBuiltinExtendedGraphemeClusterLiteral") \
    X(BUILTIN_STRING, "Swift", "_ExpressibleByBuiltinStringLiteral") \
    X(DEFAULT_INTERPOLATION, "Swift", "DefaultStringInterpolation") \
    X(INTERPOLATION_PROTOCOL, "Swift", "StringInterpolationProtocol") \
    X(POINTER_PROTOCOL, "Swift", "_Pointer") \
    X(UNSAFE_POINTER, "Swift", "UnsafePointer") X(UNSAFE_MUTABLE_POINTER, "Swift", "UnsafeMutablePointer") \
    X(UNSAFE_RAW_POINTER, "Swift", "UnsafeRawPointer") \
    X(UNSAFE_MUTABLE_RAW_POINTER, "Swift", "UnsafeMutableRawPointer") \
    X(AUTORELEASING_POINTER, "Swift", "AutoreleasingUnsafeMutablePointer") \
    X(OPAQUE_POINTER, "Swift", "OpaquePointer") X(UNMANAGED, "Swift", "Unmanaged") \
    X(KEY_PATH, "Swift", "KeyPath") X(WRITABLE_KEY_PATH, "Swift", "WritableKeyPath") \
    X(REFERENCE_WRITABLE_KEY_PATH, "Swift", "ReferenceWritableKeyPath") X(ANY_KEY_PATH, "Swift", "AnyKeyPath") \
    X(PARTIAL_KEY_PATH, "Swift", "PartialKeyPath") X(SENDABLE, "Swift", "Sendable") \
    X(SENDABLE_METATYPE, "Swift", "SendableMetatype") \
    X(COPYABLE, "Swift", "Copyable") X(ESCAPABLE, "Swift", "Escapable") \
    X(BITWISE_COPYABLE, "Swift", "BitwiseCopyable") X(OBJC_BRIDGEABLE, "Swift", "_ObjectiveCBridgeable") \
    X(DISTRIBUTED_ACTOR, "Distributed", "DistributedActor") \
    X(ACTOR, "_Concurrency", "Actor") X(MAIN_ACTOR, "_Concurrency", "MainActor") \
    X(GLOBAL_ACTOR, "_Concurrency", "GlobalActor") X(ASYNC_SEQUENCE, "_Concurrency", "AsyncSequence") \
    X(ASYNC_ITERATOR, "_Concurrency", "AsyncIteratorProtocol") \
    X(UNOWNED_EXECUTOR, "_Concurrency", "UnownedSerialExecutor") \
    X(UNSAFE_CONTINUATION, "_Concurrency", "UnsafeContinuation") \
    X(NSOBJECT, "ObjectiveC", "NSObject") X(NSZONE, "ObjectiveC", "NSZone") X(SELECTOR, "ObjectiveC", "Selector") X(OBJC_BOOL, "ObjectiveC", "ObjCBool") \
    X(NSERROR, "Foundation", "NSError") X(BRIDGED_NSERROR, "Foundation", "_BridgedStoredNSError") \
    X(CF_OBJECT, "CoreFoundation", "_CFObject") \
    X(CGFLOAT, "CoreFoundation", "CGFloat") X(REGEX, "_StringProcessing", "Regex")
#define DCL_KNOWN_MEMBERS(X) \
    /* literals and collections */ \
    X(ALLOC_ARRAY, "Swift", "", "_allocateUninitializedArray(_:)", NULL) \
    X(FINALIZE_ARRAY, "Swift", "", "_finalizeUninitializedArray(_:)", NULL) \
    X(DEALLOC_ARRAY, "Swift", "", "_deallocateUninitializedArray(_:)", NULL) \
    X(ARRAY_ADD_ASSIGN, "Swift", "Array", "+=(_:_:)", NULL) \
    X(ARRAY_FROM_SEQUENCE, "Swift", "Array", "init(_:)", NULL) \
    X(COLLECTION_ADD_ASSIGN, "Swift", "RangeReplaceableCollection", "+=(_:_:)", NULL) \
    X(ARRAY_APPEND, "Swift", "Array", "append(_:)", NULL) \
    X(ARRAY_RESERVE_APPEND, "Swift", "Array", "reserveCapacityForAppend(newElementsCount:)", NULL) \
    X(ARRAY_FORCE_CAST, "Swift", "", "_arrayForceCast(_:)", NULL) \
    X(ARRAY_TRY_CAST, "Swift", "", "_arrayConditionalCast(_:)", NULL) \
    X(DICT_UPCAST, "Swift", "", "_dictionaryUpCast(_:)", NULL) \
    X(DICT_FORCE_CAST, "Swift", "", "_dictionaryDownCast(_:)", NULL) \
    X(DICT_TRY_CAST, "Swift", "", "_dictionaryDownCastConditional(_:)", NULL) \
    X(SET_UPCAST, "Swift", "", "_setUpCast(_:)", NULL) X(SET_FORCE_CAST, "Swift", "", "_setDownCast(_:)", NULL) \
    X(SET_TRY_CAST, "Swift", "", "_setDownCastConditional(_:)", NULL) \
    X(TO_ANY_HASHABLE, "Swift", "", "_convertToAnyHashable(_:)", NULL) \
    /* key paths */ \
    X(KP_GET, "Swift", "", "_getAtKeyPath(root:keyPath:)", NULL) \
    X(KP_GET_PARTIAL, "Swift", "", "_getAtPartialKeyPath(root:keyPath:)", NULL) \
    X(KP_GET_ANY, "Swift", "", "_getAtAnyKeyPath(root:keyPath:)", NULL) \
    X(KP_SET, "Swift", "", "_setAtWritableKeyPath(root:keyPath:value:)", NULL) \
    X(KP_SET_REF, "Swift", "", "_setAtReferenceWritableKeyPath(root:keyPath:value:)", NULL) \
    X(KP_MODIFY, "Swift", "", "_modifyAtWritableKeyPath_impl(root:keyPath:)", NULL) \
    X(KP_MODIFY_REF, "Swift", "", "_modifyAtReferenceWritableKeyPath_impl(root:keyPath:)", NULL) \
    /* errors and traps */ \
    X(UNEXPECTED_NIL, "Swift", "", "_diagnoseUnexpectedNilOptional(_filenameStart:_filenameLength:_filenameIsASCII:" \
      "_line:_isImplicitUnwrap:)", NULL) \
    X(UNEXPECTED_ERROR, "Swift", "", "_unexpectedError(_:filenameStart:filenameLength:filenameIsASCII:line:)", NULL) \
    X(UNEXPECTED_ERROR_TYPED, "Swift", "", \
      "_unexpectedErrorTyped(_:filenameStart:filenameLength:filenameIsASCII:line:)", NULL) \
    X(WILL_THROW_TYPED, "Swift", "", "_willThrowTyped(_:)", NULL) \
    X(ERROR_IN_MAIN, "Swift", "", "_errorInMain(_:)", NULL) \
    X(ERROR_IN_MAIN_TYPED, "Swift", "", "_errorInMainTyped(_:)", NULL) \
    X(UNIMPLEMENTED_INIT, "Swift", "", "_unimplementedInitializer(className:initName:file:line:column:)", NULL) \
    /* pointers, bridging, numbers */ \
    X(PTR_TO_PTR, "Swift", "", "_convertPointerToPointerArgument(_:)", NULL) \
    X(INOUT_TO_PTR, "Swift", "", "_convertInOutToPointerArgument(_:)", NULL) \
    X(CONST_ARRAY_TO_PTR, "Swift", "", "_convertConstArrayToPointerArgument(_:)", NULL) \
    X(MUTABLE_ARRAY_TO_PTR, "Swift", "", "_convertMutableArrayToPointerArgument(_:)", NULL) \
    X(STRING_TO_PTR, "Swift", "", "_convertConstStringToUTF8PointerArgument(_:)", NULL) \
    X(ANYTHING_TO_OBJC, "Swift", "", "_bridgeAnythingToObjectiveC(_:)", NULL) \
    X(ANYOBJECT_TO_ANY, "Swift", "", "_bridgeAnyObjectToAny(_:)", NULL) \
    X(BRIDGE_TO_OBJC, "Swift", "_ObjectiveCBridgeable", "_bridgeToObjectiveC()", NULL) \
    X(BRIDGE_FORCE, "Swift", "_ObjectiveCBridgeable", "_forceBridgeFromObjectiveC(_:result:)", NULL) \
    X(BRIDGE_TRY, "Swift", "_ObjectiveCBridgeable", "_conditionallyBridgeFromObjectiveC(_:result:)", NULL) \
    X(BRIDGE_ANY_WAY, "Swift", "_ObjectiveCBridgeable", "_unconditionallyBridgeFromObjectiveC(_:)", NULL) \
    X(EMBEDDED_NSERROR, "Swift", "", "_getErrorEmbeddedNSError(_:)", NULL) \
    X(STORED_NSERROR, "Foundation", "_BridgedStoredNSError", "_nsError", NULL) \
    X(ERROR_TO_NSERROR, "Foundation", "", "_convertErrorToNSError(_:)", NULL) \
    X(NSERROR_TO_ERROR, "Foundation", "", "_convertNSErrorToError(_:)", NULL) \
    X(BOOL_TO_OBJC, "ObjectiveC", "", "_convertBoolToObjCBool(_:)", NULL) \
    X(OBJC_TO_BOOL, "ObjectiveC", "", "_convertObjCBoolToBool(_:)", NULL) \
    X(DOUBLE_TO_CGFLOAT, "CoreFoundation", "CGFloat", "init(_:)", "(Swift.Double) -> CoreFoundation.CGFloat") \
    X(CGFLOAT_TO_DOUBLE, "CoreFoundation", "Swift.Double", "init(_:)", "(CoreFoundation.CGFloat) -> Swift.Double") \
    X(IS_OS_AT_LEAST, "Swift", "", "_stdlib_isOSVersionAtLeast(_:_:_:)", NULL) \
    /* loops */ \
    X(MAKE_ITERATOR, "Swift", "Sequence", "makeIterator()", NULL) \
    X(SEQUENCE_FIRST_NEXT, "Swift", "", "sequence(first:next:)", NULL) \
    X(SEQUENCE_REDUCE, "Swift", "Sequence", "reduce(_:_:)", NULL) \
    X(SEQUENCE_MAP, "Swift", "Sequence", "map(_:)", NULL) \
    X(COLLECTION_MAP, "Swift", "Collection", "map(_:)", NULL) \
    X(SEQUENCE_LAZY, "Swift", "Sequence", "lazy", NULL) \
    X(ANY_SEQUENCE_DROP_FIRST, "Swift", "AnySequence", "dropFirst(_:)", NULL) \
    X(ANY_SEQUENCE_DROP_LAST, "Swift", "AnySequence", "dropLast(_:)", NULL) \
    X(ANY_SEQUENCE_PREFIX, "Swift", "AnySequence", "prefix(_:)", NULL) \
    X(ANY_SEQUENCE_SUFFIX, "Swift", "AnySequence", "suffix(_:)", NULL) \
    X(SEQUENCE_DROP_FIRST, "Swift", "Sequence", "dropFirst(_:)", NULL) \
    X(SEQUENCE_DROP_LAST, "Swift", "Sequence", "dropLast(_:)", NULL) \
    X(SEQUENCE_PREFIX, "Swift", "Sequence", "prefix(_:)", NULL) \
    X(SEQUENCE_SUFFIX, "Swift", "Sequence", "suffix(_:)", NULL) \
    X(LAZY_SEQUENCE_MAP, "Swift", "LazySequenceProtocol", "map(_:)", NULL) \
    X(LAZY_SEQUENCE_FILTER, "Swift", "LazySequenceProtocol", "filter(_:)", NULL) \
    X(ANY_COLLECTION_MAP, "Swift", "AnyCollection", "map(_:)", NULL) \
    X(COLLECTION_FIRST, "Swift", "Collection", "first", NULL) \
    X(COLLECTION_LAST, "Swift", "BidirectionalCollection", "last", NULL) \
    X(NEXT, "Swift", "IteratorProtocol", "next()", NULL) \
    X(MAKE_ASYNC_ITERATOR, "_Concurrency", "AsyncSequence", "makeAsyncIterator()", NULL) \
    X(ASYNC_NEXT, "_Concurrency", "AsyncIteratorProtocol", "next()", NULL) \
    X(ASYNC_NEXT_ISOLATED, "_Concurrency", "AsyncIteratorProtocol", "next(isolation:)", NULL) \
    /* serialization requirements of distributed actors */ \
    X(ENCODE_ARGUMENT, "Distributed", "DistributedTargetInvocationEncoder", "recordArgument(_:)", NULL) \
    X(ENCODE_RESULT, "Distributed", "DistributedTargetInvocationEncoder", "recordReturnType(_:)", NULL) \
    X(DECODE_ARGUMENT, "Distributed", "DistributedTargetInvocationDecoder", "decodeNextArgument()", NULL) \
    X(DELIVER_RESULT, "Distributed", "DistributedTargetInvocationResultHandler", "onReturn(value:)", NULL) \
    X(REMOTE_CALL, "Distributed", "DistributedActorSystem", "remoteCall(on:target:invocation:throwing:returning:)", NULL) \
    X(REMOTE_CALL_VOID, "Distributed", "DistributedActorSystem", "remoteCallVoid(on:target:invocation:throwing:)", NULL) \
    X(INVOKE_HANDLER, "Distributed", "DistributedActorSystem", "invokeHandlerOnReturn(handler:resultBuffer:metatype:)", NULL) \
    /* actors and async calls of Objective-C */ \
    X(ACTOR_EXECUTOR, "_Concurrency", "Actor", "unownedExecutor", NULL) \
    X(GLOBAL_ACTOR_SHARED, "_Concurrency", "GlobalActor", "shared", NULL) \
    X(CHECK_EXECUTOR, "_Concurrency", "", \
      "_checkExpectedExecutor(_filenameStart:_filenameLength:_filenameIsASCII:_line:_executor:)", NULL) \
    X(RUN_BRIDGED_ASYNC, "_Concurrency", "", "_runTaskForBridgedAsyncMethod(_:)", NULL) \
    X(CHECKED_CONT, "_Concurrency", "", "_createCheckedContinuation(_:)", NULL) \
    X(CHECKED_THROWING_CONT, "_Concurrency", "", "_createCheckedThrowingContinuation(_:)", NULL) \
    X(RESUME_CHECKED, "_Concurrency", "", "_resumeCheckedContinuation(_:_:)", NULL) \
    X(RESUME_CHECKED_THROWING, "_Concurrency", "", "_resumeCheckedThrowingContinuation(_:_:)", NULL) \
    X(RESUME_CHECKED_ERROR, "_Concurrency", "", "_resumeCheckedThrowingContinuationWithError(_:_:)", NULL) \
    X(RESUME_UNSAFE, "_Concurrency", "", "_resumeUnsafeContinuation(_:_:)", NULL) \
    X(RESUME_UNSAFE_THROWING, "_Concurrency", "", "_resumeUnsafeThrowingContinuation(_:_:)", NULL) \
    X(RESUME_UNSAFE_ERROR, "_Concurrency", "", "_resumeUnsafeThrowingContinuationWithError(_:_:)", NULL)
typedef enum DclKnown {
#define X(id, module, name) DCL_K_##id,
    DCL_KNOWN_TYPES(X)
#undef X
#define X(id, module, type, full_name, type_text) DCL_K_##id,
    DCL_KNOWN_MEMBERS(X)
#undef X
    DCL_K_COUNT
} DclKnown;
/* NULL if its module is not imported or not available; the caller refuses. */
const Dcl *dcl_known(OneCx *cx, DclKnown which);
static inline bool dcl_is_known(OneCx *cx, const Dcl *d, DclKnown which) { return d && d == dcl_known(cx, which); }

/* Members with this base name of the type or protocol itself and of all its extensions in any visible module; not
 * inherited ones. Source order, this module first. False: not known. */
bool dcl_lookup(OneCx *cx, const Dcl *nominal, StrView name, DclList *out);
/* The name of `d` means one thing only: in `type`, in what that inherits and in the protocols that this module gives it,
 * or, with `type` NULL, outside of types. Variables with the same name hide each other. False too: not known. */
bool dcl_only_name(OneCx *cx, const Dcl *d, const Dcl *type);
/* The macros that `#name` (`freestanding`) or `@name` can mean in the file with that number, all overloads: those of the
 * module hide imported ones. `module`: of `#Module::name`, may be empty. False: one of them cannot be read. */
bool dcl_macros(OneCx *cx, uint32_t file, StrView module, StrView name, bool freestanding, DclList *out);
bool dcl_macros_of(OneCx *cx, const Dcl *scope, StrView module, StrView name, bool freestanding, DclList *out);

/* The functions, variables and types at the top level of any module that `name` can mean in that file. False: one of them
 * cannot be read. */
bool dcl_top_named(OneCx *cx, uint32_t file, StrView name, DclList *out);

/* What the name of an attribute refers to at the place `scope`. BUILT_IN: one of the language's own. *out is the
 * property wrapper, result builder, global actor or macro. Works as soon as the names are entered. */
typedef enum DclAttr {
    DCL_ATTR_UNKNOWN = 0, DCL_ATTR_BUILT_IN, DCL_ATTR_WRAPPER, DCL_ATTR_BUILDER, DCL_ATTR_GLOBAL_ACTOR, DCL_ATTR_MACRO
} DclAttr;
DclAttr dcl_attr(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **out);
/* The same for a place that has no Dcl yet. `in_body`: on a parameter, on a local variable, or in a type that is declared
 * inside a function, accessor or closure. If a macro and a wrapper have the name, that decides. */
DclAttr dcl_attr_at(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, bool in_body, const Dcl **out);
const Dcl *dcl_attr_alias(OneCx *cx, const AstAttr *attr, const Dcl *scope, uint32_t file, const Dcl **owner);
/* The texts of its @_semantics attributes. False: not known. The tree builder refuses a call of a function whose text
 * starts with "typechecker." unless it has a node for exactly that one, and with "oslog.": such a body only traps. */
bool dcl_semantics(OneCx *cx, const Dcl *d, const StrView **out, uint32_t *count);
/* Whether an enum says a raw type behind its name. One that writes out RawRepresentable has none. */
bool dcl_has_raw_type(OneCx *cx, const Dcl *type, bool *out);
/* That type, or NULL. */
bool dcl_raw_type(OneCx *cx, const Dcl *type, const Ty **out);

/* ---- Context ---- */

static inline bool dcl_is_type(const Dcl *d) {
    return d->kind == DCL_STRUCT || d->kind == DCL_ENUM || d->kind == DCL_CLASS || d->kind == DCL_ACTOR;
}
/* The type a member belongs to: looks through extensions and storage. NULL outside types. */
const Dcl *dcl_nominal(OneCx *cx, const Dcl *d);
const Dcl *dcl_module_of(const Dcl *d);
/* Whether the file of the module with this number imports the module that declares `d`, itself or through another one that
 * exports it again. With the feature MemberImportVisibility no other member is found. */
bool dcl_imports_home_of(OneCx *cx, uint32_t file, const Dcl *d);
bool dcl_in_package(const Dcl *d);     /* of this module or another one of its package: `package` can be seen */
const char *dcl_module_abi_name(OneCx *cx, const Dcl *module);       /* the name that symbols use */
/* The options that say what the source of the module of `d` means: only language mode, features and default isolation count.
 * NULL: a library, whose interface has all of it in words. */
const OneOptions *dcl_options_of(const OneCx *cx, const Dcl *d);
/* The language mode in which the module of `d` was built, 5 or 6; 0: not known. Declarations of C count as 5: nobody has
 * checked their concurrency either. */
uint32_t dcl_built_in(OneCx *cx, const Dcl *d);
/* The declaration in the `@abi` of `d`, which gives it its symbols; nothing else finds it. Made anew each time. NULL: there is
 * no such attribute, or it cannot be read. */
const Dcl *dcl_abi_decl(OneCx *cx, const Dcl *d);
/* The language mode in which the module of `d` was built, 5 or 6; 0: not known. Declarations of C count as 5: nobody has
 * checked their concurrency either. */
uint32_t dcl_built_in(OneCx *cx, const Dcl *d);
/* The module of `d` was built without ImplicitOpenExistentials, as its flags in the image say. False: it was not, or nobody knows. */
bool dcl_keeps_boxes(OneCx *cx, const Dcl *d);
/* A function written in the body of another one. */
static inline bool dcl_is_local_func(const Dcl *d) {
    const Dcl *p = d && d->kind == DCL_FUNC ? d->parent : NULL;
    return p && (p->kind == DCL_FUNC || p->kind == DCL_INIT || p->kind == DCL_DEINIT || p->kind == DCL_ACCESSOR);
}
bool dcl_is_local(const Dcl *d);                                     /* declared inside a function */
bool dcl_is_in_code(const Dcl *d);                                   /* the same, or a parameter, or an accessor of one, but no member of a local type */
bool dcl_is_transparent(const Dcl *d);                               /* a function of the library with , also on its property */
typedef enum { DCL_INLINE_DEFAULT, DCL_INLINE_NEVER, DCL_INLINE_ALWAYS } DclInline;
DclInline dcl_inline_hint(const Dcl *d);
bool dcl_is_readonly_import(const Dcl *d);
/* The nearest declaration that contains `d` and is part of its symbol, for local ones a function. */
const Dcl *dcl_context(const Dcl *d);
/* Text that tells private declarations of different files apart, and the number of local ones; NULL / 0 if none. */
const char *dcl_discriminator(OneCx *cx, const Dcl *d);
/* The same text for something private in a file of this module that has no Dcl yet. */
const char *dcl_file_discriminator(OneCx *cx, uint32_t file);
uint32_t dcl_local_index(OneCx *cx, const Dcl *d);
/* The body that a local declaration is written in, which tells closures apart; the tree builder says so. *body NULL: that of
 * its context itself. False: it is in a closure that nobody has named. */
void dcl_set_body_around(const Dcl *d, const struct TtBody *body);
bool dcl_body_around(OneCx *cx, const Dcl *d, const struct TtBody **body);
/* The tree of a local function, for the members of local types beside it, which have trees of their own. NULL: not built. */
void dcl_set_local_body(const Dcl *func, const struct TtBody *body);
const struct TtBody *dcl_local_body(const Dcl *func);
DclReach dcl_reach(OneCx *cx, const Dcl *d);
/* Where the code of `d` is. Only for what our own source declares as dynamic is this not how one reaches it. */
DclReach dcl_home(OneCx *cx, const Dcl *d);
/* Its interface shows its default arguments, and no library has a function for them: whoever needs one makes a copy. */
bool dcl_shares_defaults(OneCx *cx, const Dcl *func);
/* Another module of this build declares it, so we know all of it, and it does not change without us being compiled again,
 * unless DCL_F_RESILIENT says that it may. */
bool dcl_built_here(const Dcl *d);
bool dcl_from_header(const Dcl *d);
/* A Swift class or actor whose metadata layout (vtable, base offset) may change in another module, even if `@_fixed_layout`. */
bool dcl_has_resilient_metadata(OneCx *cx, const Dcl *d);
const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d);       /* NULL: not from a header */
uint32_t dcl_introduced(OneCx *cx, const Dcl *d);                    /* system version, 0: always there */
/* A file of this module imports the module of `d` with @_weakLinked: whatever it has may be missing. */
bool dcl_is_weakly_imported(OneCx *cx, const Dcl *d);
/* Whether its own module says that nobody outside may rely on the layout of this type, or it cannot be named there. It counts
 * only where that module is built for library evolution. */
bool dcl_promises_layout(const Dcl *type);
/* @backDeployed(before:): the version from which the library has the symbol; for an accessor that of its property.
 * 0: not known, or not back-deployed. */
uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func);
const char *dcl_why(OneCx *cx, const Dcl *d);                        /* reason of the last "not known" about d */
/* For the text forms and dumps of tests: "M.Box.set(_:at:)"; an accessor "M.Box.n.get", also set, modify, read, willSet,
 * didSet, init, address, mutableAddress; a member that M adds to a type of another module "M.(Swift.Int).printed()"; a
 * local type "M.go().Local". Not always unique: overloads and private twins need the type as well. */
const char *dcl_full_name(OneCx *cx, const Dcl *d);

/* ---- Types ---- */

/* Parameters and requirements of `d` and everything around it. *out is NULL if it is not generic. False: unknown. */
bool dcl_sig(OneCx *cx, const Dcl *d, const GenSig **out);
/* What a protocol demands of its Self, $0_0: inherited protocols, conformances and equalities of associated types. Minimal
 * and in ABI order; without `$0_0: P` itself, which is all that dcl_sig(proto) says. NULL: not known. */
const GenSig *dcl_req_sig(OneCx *cx, const Dcl *proto);
/* What that is made from, as written: requirements on $0_0 and its associated types, inherited protocols as `$0_0: Base`,
 * same-type and superclass requirements, AnyObject, requirements written on an associated type, and GEN_INVERSE for
 * ~Copyable and ~Escapable, also on $0_0. Subjects come from ty_assoc(.., NULL), so this never asks for a signature:
 * ty_sig reduces with it. False: not known. */
bool dcl_proto_reqs(OneCx *cx, const Dcl *proto, const GenReq **out, uint32_t *count);
/* What `protocol P<A, B>` names, in that order: the associated types that others only repeat. They live in cx->scratch.
 * False: not known. */
bool dcl_primary(OneCx *cx, const Dcl *proto, DclList *out);
/* The protocol and all it inherits, itself first, and whether only classes can conform. From the clauses alone: what is
 * demanded of associated types is not looked at, so `any P` can be made while that is being read. False: not known. */
bool dcl_proto_family(OneCx *cx, const Dcl *proto, DclList *out, bool *class_bound);
/* The superclass as declared, in terms of the class's own parameters. *out NULL: a root class. False: not known. */
bool dcl_superclass(OneCx *cx, const Dcl *cls, const Ty **out);
/* The name written for the parameter (depth, index) of that signature, for messages. Empty: `some P` or not known. */
StrView dcl_generic_name(OneCx *cx, const Dcl *d, uint32_t depth, uint32_t index);
/* The type of `self` in a type or extension; for a protocol the parameter $0_0. */
const Ty *dcl_self_type(OneCx *cx, const Dcl *type_or_ext);
/* Functions, inits, cases and subscripts: a TY_FUNC of their own parameters, without self. Variables: the type of the
 * value (weak ones: the Optional). Types: their declared type.
 * A binding without annotation has the type of its initial value: tq_infer_binding is asked, once. If that needs the
 * answer it is just working out (`let a = b; let b = a`), the inner question gets TY_UNKNOWN and nothing is kept.
 * A computed variable without annotation, which only expansion makes, has the type of the one expression its getter
 * returns, asked for in the same way. */
const Ty *dcl_type(OneCx *cx, const Dcl *d);
/* The type that an AstType means inside `scope`. For annotations in bodies. */
const Ty *dcl_resolve(OneCx *cx, const AstType *type, const Dcl *scope);
/* The same where a value follows. *left_out becomes true, and the type is unknown, if the value has to say a part of it: the
 * arguments of a generic type (`let s: Set = [1]`), or `_`. */
const Ty *dcl_resolve_open(OneCx *cx, const AstType *type, const Dcl *scope, bool *left_out);
/* What the name in `type` means, if that was found out before: in the body of a library function, whose image knows the
 * names of written types only, for one that stood in an expression. */
void dcl_note_named(OneCx *cx, const AstType *type, const Dcl *meant);
/* The same for the type of a parameter: with what `inout`, `@escaping` and so on say about it. */
const Ty *dcl_resolve_param(OneCx *cx, const AstType *type, const Dcl *scope, TyParam *out, bool *left_out);
/* `any P<A, B>`: what argument `index`, the type `type`, demands of the existential. False: P has no such argument. */
bool dcl_primary_req(OneCx *cx, const Dcl *proto, uint32_t index, const Ty *type, GenReq *out);
/* Fills in what a function type means where no word says it: @Sendable with a global actor, the actor of the caller. */
void dcl_func_defaults(const OneOptions *of_module, TyFunc *f);
/* The one type behind the `some` result, or NULL if this file may not know it or has to ask the runtime. */
const Ty *dcl_opaque_underlying(OneCx *cx, const Dcl *owner, uint32_t index);
/* What is behind it may depend on the system: `if #available(iOS 26, *) { return a }` in front of the other returns gives
 * a type of its own. The first one that holds counts. */
typedef struct DclBehind {
    const Ty *type;
    uint32_t version;                /* of the system, as in #available; 0: it always holds */
} DclBehind;
/* For the body itself and the record of the declaration, which are also made here for a library function that hands out
 * its body. False: neither is written here. A count of 0: the stock compiler would know, we do not. */
bool dcl_opaque_choices(OneCx *cx, const Dcl *owner, uint32_t index, const DclBehind **out, uint32_t *count);
uint32_t dcl_opaque_count(OneCx *cx, const Dcl *owner);
/* What is promised about it: requirements on PARAM(depths of the owner, index). */
const GenSig *dcl_opaque_sig(OneCx *cx, const Dcl *owner);

typedef enum DclIsoKind {
    DCL_ISO_NONE = 0, DCL_ISO_CALLER, DCL_ISO_GLOBAL_ACTOR, DCL_ISO_SELF, DCL_ISO_PARAM, DCL_ISO_ERASED, DCL_ISO_UNKNOWN
} DclIsoKind;
typedef struct DclIso {
    DclIsoKind kind;
    const Ty *actor;               /* GLOBAL_ACTOR */
    uint32_t param;                /* PARAM */
    bool maybe;                    /* GLOBAL_ACTOR, of an init that nobody wrote: or it belongs to none, which is not known */
    bool older;                    /* GLOBAL_ACTOR, from before concurrency: of a header, or written with `@preconcurrency`, also
                                    * where it is taken over from there. Symbols of such declarations leave concurrency out. */
} DclIso;
/* Written, inherited, inferred, or the default of the module. */
DclIso dcl_isolation(OneCx *cx, const Dcl *d);
/* DclIso.older, also for the init that nobody wrote. */
bool dcl_is_older(OneCx *cx, const Dcl *d, bool *known);
/* Whether the top-level code of this file waits: then it is a task on the main actor in every language mode. */
bool dcl_script_waits(OneCx *cx, uint32_t file);
/* A global that top-level code sets, in its order. */
bool dcl_is_script_variable(const OneCx *cx, const Dcl *d);
/* A stored property of this module whose memory never changes under a reader on another actor: a `let`, or any stored
 * property of a struct, since the reader has its own copy. If its type is Sendable, nobody has to go to the actor. */
bool dcl_is_shared_memory(OneCx *cx, const Dcl *d);
/* Whether code elsewhere that uses `d`, which belongs to a global actor, without `await` only gets a warning: in language
 * mode 6 if it is not async, in mode 5 always. */
bool dcl_isolation_only_warns(OneCx *cx, const Dcl *d);
/* Of a header, or `@preconcurrency` is written there: who uses it from code without actors only gets warnings. */
bool dcl_is_from_before_concurrency(OneCx *cx, const Dcl *d);
/* Whether `d` or something around it says a word about concurrency: `async`, @Sendable, an actor or `nonisolated`, written
 * there and not inferred. In language mode 5 stock is stricter with such code. */
bool dcl_uses_concurrency(OneCx *cx, const Dcl *d);

/* ---- Parameters ---- */

typedef enum DclDefault {
    DCL_DEF_NONE = 0,
    DCL_DEF_GENERATOR,             /* call the default-argument function that its module exports */
    DCL_DEF_CLIENT,                /* evaluate `expr` at the call */
    DCL_DEF_CALLER,                /* #file, #line, #function, ...: value of the call site */
} DclDefault;

typedef struct DclParam {          /* in the order of the declaration */
    StrView label, name;           /* label "" for `_` */
    const Ty *type;                /* element type if variadic */
    TyOwn own;
    bool variadic, autoclosure, isolated, sending;   /* escaping or not: TyFunc.escaping of `type` */
    bool inherits_actor;           /* @_inheritActorContext: a closure written here may run on the actor around it */
    bool keeps_actor;              /* the same with (always): it does, even if it never uses that actor */
    bool implied_self;             /* @_implicitSelfCapture: a closure written here need not say `self.` */
    DclDefault def;
    const AstExpr *expr;           /* the default, if its text is known */
    const Dcl *builder;            /* result builder written on the parameter, or NULL */
    const Dcl *decl;               /* the DCL_PARAM; NULL for a case */
} DclParam;
/* False: unknown. */
bool dcl_params(OneCx *cx, const Dcl *d, const DclParam **out, uint32_t *count);
/* Whose functions make the DCL_DEF_GENERATOR defaults of `func`: itself, or the written init that a class takes over. */
const Dcl *dcl_default_owner(OneCx *cx, const Dcl *func);
/* `own` is the init that a class inherits from `init`, directly or over the classes between. */
bool dcl_inherits_init(OneCx *cx, const Dcl *own, const Dcl *init);
/* An init of the superclass that a class does not take over: it fills the slot in the vtable and only traps. */
bool dcl_init_traps(const Dcl *d);
const Dcl *dcl_self_param(OneCx *cx, const Dcl *func);
/* A declaration inside a body, made from its facts, for the text form of tt.h: variables, closure parameters and local
 * functions that have no AstDecl. dcl_type, dcl_sig, dcl_params, dcl_storage and dcl_isolation answer from them. Never
 * found by dcl_find. `like`: kind, name, flags, parent, sub, loc, taken over as they are. `sig` NULL: that of the parent.
 * `ref` NULL: ordinary storage. */
const Dcl *dcl_add_fact(OneCx *cx, const Dcl *like, const Ty *type, const GenSig *sig, const DclParam *params,
                        uint32_t param_count, const TyRefKind *ref, DclIso iso);

/* ---- Storage ---- */

typedef struct DclStorage {
    bool stored;                   /* has memory of its own */
    bool maybe_stored;             /* `stored` is false, but the library states only the accessors: nobody may conclude more */
    bool settable;
    bool observed;
    TyRefKind ref;                 /* meaningful if is_ref */
    bool is_ref;                   /* weak, unowned, unowned(unsafe) */
    bool copies;                   /* @NSCopying: the setter keeps a copy of what it gets */
    bool direct_here;              /* this file may touch the memory instead of calling accessors */
    bool get_mutating, set_nonmutating;
    uint32_t written;              /* 1 << DclAcc for every accessor in the source */
    uint32_t entry_points;         /* 1 << DclAcc for every accessor that has a symbol, witness or vtable slot */
    const AstExpr *init;           /* initial value, NULL if none. `let (a, b) = v`: the one of all names */
    /* With an `init` accessor, @storageRestrictions: the stored properties that it sets and those that it may read. In
     * an init, `self.x = v` calls that accessor while the first ones are unset, and the setter afterwards. */
    DclList initializes, accesses;
} DclStorage;
bool dcl_storage(OneCx *cx, const Dcl *var_or_subscript, DclStorage *out);
/* @_rawLayout(like: T), (likeArrayOf: T, count: N), (size: s, alignment: a). `like` NULL: the numbers count. */
typedef struct DclRawLayout {
    const Ty *like, *count;        /* `count` NULL: one */
    uint32_t size, align;
    bool moves_as_like;
} DclRawLayout;
bool dcl_raw_layout(OneCx *cx, const Dcl *type, DclRawLayout *out);
/* The accessor as a declaration, implicit ones included. NULL if there is none. */
const Dcl *dcl_accessor(OneCx *cx, const Dcl *var_or_subscript, DclAcc which);
/* False: this file may read `d` but not set it, as `private(set)` says. Inside one file dcl_nominal has to decide. */
bool dcl_sees_setter(OneCx *cx, const Dcl *d);
/* Whether code standing at `from` can see `d` (access level, imports, and @_spi groups). */
bool dcl_sees(const Dcl *d, const Dcl *from);

/* ---- Lists. The order is that of the ABI. Layout, metadata and lowering must use these and no other. ---- */

/* As written, active #if branches only; `_x` and `$x` of a wrapped property stand right behind it. Then those that the
 * compiler adds, DCL_F_IMPLICIT, in any order (dcl_vtable sorts them): inits that a class inherits, the default and the
 * memberwise init, derived members, what dcl_add_member added. */
bool dcl_members(OneCx *cx, const Dcl *type_or_ext, DclList *out);
/* The same, but already known while members are expanded: then only the types, aliases and associated types are there. */
bool dcl_member_types(OneCx *cx, const Dcl *type_or_ext, DclList *out);
/* The associated types that a protocol declares itself. Known since its name is entered, and so while members are derived;
 * only where a macro may still add to them it is not. */
bool dcl_assocs(OneCx *cx, const Dcl *proto, DclList *out);
bool dcl_fields(OneCx *cx, const Dcl *type, DclList *out);           /* stored instance properties */
/* What inits give a first value: the stored properties, and those with an init accessor, which stand for the ones they
 * initialize. In the order of the source. */
bool dcl_init_fields(OneCx *cx, const Dcl *type, DclList *out);
const Dcl *dcl_set_through(const Dcl *field);   /* the property whose init accessor sets this stored one; NULL: none */
bool dcl_value_replaced(const Dcl *field);      /* the initial value of that property is used and not its own */
bool dcl_set_twice(const Dcl *field);           /* more than one property has an init accessor that sets it */
bool dcl_has_init_accessor(const Dcl *var);
/* Not one that only stands for the init of a property wrapper. */
bool dcl_calls_init_accessor(const Dcl *var);
bool dcl_cases(OneCx *cx, const Dcl *type, DclList *out);
bool dcl_extensions(OneCx *cx, const Dcl *type, DclList *out);       /* of this module */
/* Everything the file declares at top level, in order; nested ones through dcl_members. */
bool dcl_top_level(OneCx *cx, uint32_t file, DclList *out);

typedef struct DclSlot {
    const Dcl *func;               /* function, init or accessor that fills the slot */
    const Dcl *base;               /* the declaration that introduced it */
    const Dcl *owner;              /* class that introduced it */
    bool allocating;               /* the allocating form of an init */
    bool new_slot;                 /* introduced by this class: gets a method descriptor */
    bool removed;                  /* the slot exists, nothing may call it */
} DclSlot;
/* Slots that this class adds, then the overrides of inherited ones. */
bool dcl_vtable(OneCx *cx, const Dcl *cls, const DclSlot **out, uint32_t *count);
/* The declaration of the superclass, or the requirement of an inherited protocol, that `d` (function, init, storage,
 * accessor, associated type) overrides or repeats, one step up; *out NULL: none. False: not known. A call of `d` goes
 * through the entry of the first one up that chain that has an entry of its own. */
bool dcl_overridden(OneCx *cx, const Dcl *d, const Dcl **out);
/* Whether the full type of an override fits the inherited slot after substitution, independent of visibility.
 * False: not known. */
bool dcl_override_fits(OneCx *cx, const Dcl *d, const Dcl *base, bool *out);

typedef enum DclReqKind { DCL_REQ_BASE = 0, DCL_REQ_ASSOC_TYPE, DCL_REQ_ASSOC_CONF, DCL_REQ_FUNC } DclReqKind;
typedef struct DclReq {
    DclReqKind kind;
    const Dcl *decl;               /* FUNC: function, init or accessor. ASSOC_TYPE: the associated type */
    const Ty *subject;             /* BASE and ASSOC_CONF: `subject: proto`, in terms of $0_0 */
    const Dcl *proto;
    bool has_default;
} DclReq;
/* The entries of a witness table after its first word. One that repeats a requirement of an inherited protocol has none. */
bool dcl_requirements(OneCx *cx, const Dcl *proto, const DclReq **out, uint32_t *count);

/* One record per conformance: the same conformance is the same pointer. */
typedef struct DclConf {
    const Dcl *type, *proto;
    const Dcl *where;              /* the type or extension that states it */
    const GenSig *sig;             /* signature of `where`: its extra requirements are the conditions */
    bool conditional, derived, retroactive, implied, unavailable;
    bool preconcurrency, unchecked;
    /* NONE or GLOBAL_ACTOR; follows `@Actor P`, `nonisolated P` and the default of the module. An isolated conformance
     * has a flag and the actor in its record, and other witness thunks. UNKNOWN: the file that emits or uses it is
     * refused. */
    DclIso iso;
} DclConf;
/* Conformances that this module states for `type`. False: not known. */
bool dcl_conformances(OneCx *cx, const Dcl *type, const DclConf *const **out, uint32_t *count);
/* The protocols of a type of another module of the build, with inherited ones; none for a type of this module or of a
 * library. False: not known. */
bool dcl_protocols_in_build(OneCx *cx, const Dcl *type, DclList *out);
/* From any module. *out NULL: there is none. False: not known. */
bool dcl_find_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const DclConf **out);
/* Whether an object of type `base` may lack the member, so that a use of it is Optional: an optional requirement. A class of
 * a header has every member of the protocols that its headers name as its own, and so have its subclasses (measured). */
bool dcl_may_lack(OneCx *cx, const Dcl *member, const Ty *base, const GenSig *sig);
/* For dcl_find_conformance, which makes the one DclConf: the type or extension of an image that states it. *where NULL:
 * none does. False: not known. Not asked for a library written as source (dcl_add_prelude): its declarations have `image`
 * set as well, but there is no image, and their extensions are read like those of this module. */
bool dcl_image_conformance(OneCx *cx, const Dcl *type, const Dcl *proto, const Dcl **where, bool *implied,
                           bool *unavailable);

typedef struct DclWitness {
    /* What satisfies the requirement; NULL: optional requirement left out. For an associated type the typealias or nested
     * type; if it was inferred, an implicit DCL_TYPEALIAS whose dcl_type is the answer. */
    const Dcl *decl;
    const GenSig *sig;             /* the conformance's parameters, then the requirement's own at the next depth; or NULL */
    const Substs *subs;            /* for `decl`, in terms of `sig` */
    bool is_default;               /* from an extension of the protocol */
} DclWitness;
/* The implementation available for an arbitrary Self conforming to the protocol. */
bool dcl_default_witness(OneCx *cx, const Dcl *requirement, DclWitness *out);
bool dcl_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out);
/* For the value of something that does not change, not for a call, which goes through the table of the library: the default that
 * a library has taken for a conformance of its own. It has to be as public as the requirement, so the interface shows it.
 * False: more than one member fits, or not all are known. */
bool dcl_library_default(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out);
/* A default usable by the optimizer on a frozen library type. */
bool dcl_inline_default(OneCx *cx, const DclConf *conf, const Dcl *requirement, DclWitness *out);
/* After dcl_witness did not know: is it that the member that fits needs a newer system than the requirement? That is an
 * error of the program, and dcl_why of the requirement words it. *at: the name of the member; line 0: in another file. */
bool dcl_late_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, SrcLoc *at);
/* True: nothing satisfies it, and everything that could was looked at. For a program that is wrong, after dcl_witness gave
 * no answer. *relabelled: the one function or init that would, if it had the labels of the requirement; or NULL. */
bool dcl_lacks_witness(OneCx *cx, const DclConf *conf, const Dcl *requirement, const Dcl **relabelled);
/* Whether `d` (a member of `cls`) matches the `@objc` protocol requirement `req` by shape, storage settability, and type.
 * When `inherited` is true (the protocol comes from a superclass), only optional requirements can be satisfied. */
bool dcl_matches_objc_req(OneCx *cx, const Dcl *cls, const Dcl *d, const Dcl *req, bool inherited);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_DCL_H */

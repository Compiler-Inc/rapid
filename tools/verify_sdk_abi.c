/* verify_sdk_abi: cross-check every Clang-imported ObjC/C declaration in a Format-6 SDK image
 * against Objective-C runtime type encodings, sibling completion-handler signatures, error
 * conventions, ownership flags, and rapidc's lowering assumptions.
 *
 * usage: verify_sdk_abi <sdk.img> [--max-examples N] [--category NAME] [--all] [--json-summary]
 * Exit status: 0 when zero silent mismatches are found, 1 when any silent mismatch exists, 2 on error.
 */
#include "../sdk/sdk_build.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    MAX_ENC_ARGS = 64,
    MAX_TYPE_DEPTH = 32,
};

typedef enum IssueKind {
    ISS_ENC_MISSING = 0,
    ISS_ENC_PARSE_FAIL,
    ISS_ENC_SIMD_OMITTED,
    ISS_ENC_SEL_ARITY,
    ISS_PARAM_COUNT_MISMATCH,
    ISS_TYPE_BOOL_VS_PTR,
    ISS_TYPE_PTR_VS_SCALAR,
    ISS_TYPE_BLOCK_MISMATCH,
    ISS_TYPE_RECORD_MISMATCH,
    ISS_TYPE_SEL_MISMATCH,
    ISS_TYPE_INT_WIDTH_MISMATCH,
    ISS_TYPE_FLOAT_MISMATCH,
    ISS_MISSING_ERROR_FLAG,
    ISS_BAD_ERROR_INDEX,
    ISS_ERROR_PARAM_NOT_PTR_OBJ,
    ISS_ERROR_PARAM_INNER,
    ISS_ERROR_VOID_NON_BOOL,
    ISS_ERROR_NONOPT_SCALAR,
    ISS_ERROR_OPT_NON_OBJ_PTR,
    ISS_ERROR_BOOL_NON_VOID,
    ISS_MISSING_HANDLER_FLAG,
    ISS_BAD_HANDLER_INDEX,
    ISS_HANDLER_NOT_BLOCK,
    ISS_HANDLER_INNER,
    ISS_ASYNC_NONVOID_OBJC_RET,
    ISS_ASYNC_UNSUPPORTED_FLAG,
    ISS_ASYNC_MISSING_BOOL_FLAG,
    ISS_ASYNC_BOOL_WITH_VALUE,
    ISS_ASYNC_BOOL_BAD_PARAM0,
    ISS_ASYNC_ARITY_MISMATCH,
    ISS_ASYNC_THROW_WITHOUT_ERR,
    ISS_ASYNC_NOTHROW_WITH_ERR,
    ISS_ASYNC_INNER_ERR_PARAM,
    ISS_ASYNC_HANDLER_NONVOID,
    ISS_ASYNC_HANDLER_TYPE_MISMATCH,
    ISS_ASYNC_HANDLER_RESULT_OPT,
    ISS_ASYNC_HANDLER_NO_SIBLING,
    ISS_ASYNC_FLAG_BOOL_OK,
    ISS_ASYNC_FLAG_TRUE_OK,
    ISS_PROP_ENC_MISSING,
    ISS_PROP_TYPE_MISMATCH,
    ISS_PTR_UNSEEN_INNER,
    ISS_RETAIN_OWNERSHIP_ODD,
    ISS_CFUNC_SELF_OOB,
    ISS_CFUNC_ERROR_FLAG,
    ISS_CFUNC_ASYNC_FLAG,
    ISS_CFUNC_ARITY_MISMATCH,
    ISS_COUNT
} IssueKind;

typedef enum Severity {
    SEV_SILENT = 0,     /* rapidc would silently emit wrong ABI / crash / invert error */
    SEV_REFUSED,        /* rapidc currently refuses cleanly (unsupported, not silent) */
    SEV_INFO,           /* informational / verified OK / stats */
} Severity;

typedef struct IssueMeta {
    const char *name;
    Severity sev;
    const char *desc;
} IssueMeta;

static const IssueMeta issue_meta[ISS_COUNT] = {
    [ISS_ENC_MISSING]              = { "enc_missing",              SEV_SILENT,  "ObjC method has empty type encoding" },
    [ISS_ENC_PARSE_FAIL]           = { "enc_parse_fail",           SEV_SILENT,  "ObjC method type encoding failed to parse" },
    [ISS_ENC_SIMD_OMITTED]         = { "enc_simd_omitted",         SEV_INFO,    "Clang omitted SIMD vector code in ObjC encoding" },
    [ISS_ENC_SEL_ARITY]            = { "enc_sel_arity",            SEV_SILENT,  "selector colon count != encoded arg count" },
    [ISS_PARAM_COUNT_MISMATCH]     = { "param_count_mismatch",     SEV_SILENT,  "Swift param count + dropped != encoded arg count" },
    [ISS_TYPE_BOOL_VS_PTR]         = { "type_bool_vs_ptr",         SEV_SILENT,  "ObjC BOOL vs Swift pointer/object/class" },
    [ISS_TYPE_PTR_VS_SCALAR]       = { "type_ptr_vs_scalar",       SEV_SILENT,  "ObjC object/pointer vs Swift scalar" },
    [ISS_TYPE_BLOCK_MISMATCH]      = { "type_block_mismatch",      SEV_SILENT,  "ObjC block (@?) vs non-function Swift type" },
    [ISS_TYPE_RECORD_MISMATCH]     = { "type_record_mismatch",     SEV_SILENT,  "ObjC struct/union vs Swift object/pointer" },
    [ISS_TYPE_SEL_MISMATCH]        = { "type_sel_mismatch",        SEV_SILENT,  "ObjC SEL (:) vs non-Selector Swift type" },
    [ISS_TYPE_INT_WIDTH_MISMATCH]  = { "type_int_width_mismatch",  SEV_SILENT,  "ObjC integer width != Swift integer width" },
    [ISS_TYPE_FLOAT_MISMATCH]      = { "type_float_mismatch",      SEV_SILENT,  "ObjC float/double vs non-floating Swift type" },
    [ISS_MISSING_ERROR_FLAG]       = { "missing_error_flag",       SEV_SILENT,  "throws ObjC method lacks SDK_FOREIGN_ERROR_PARAM" },
    [ISS_BAD_ERROR_INDEX]          = { "bad_error_index",          SEV_SILENT,  "error_param out of bounds or UINT32_MAX" },
    [ISS_ERROR_PARAM_NOT_PTR_OBJ]  = { "error_param_not_ptr_obj",  SEV_SILENT,  "error_param encoding is not ^@ / ^" },
    [ISS_ERROR_PARAM_INNER]        = { "error_param_inner",        SEV_INFO,    "NSError** is not the last parameter" },
    [ISS_ERROR_VOID_NON_BOOL]      = { "error_void_non_bool",      SEV_SILENT,  "throws -> Void but ObjC return is not B/c" },
    [ISS_ERROR_NONOPT_SCALAR]      = { "error_nonopt_scalar",      SEV_SILENT,  "throws -> non-Optional scalar (SIGN_NIL invalid)" },
    [ISS_ERROR_OPT_NON_OBJ_PTR]    = { "error_opt_non_obj_ptr",    SEV_INFO,    "throws -> Optional with non-obj/ptr ObjC return" },
    [ISS_ERROR_BOOL_NON_VOID]      = { "error_bool_non_void",      SEV_SILENT,  "throws -> Bool (non-Void) on ObjC BOOL return" },
    [ISS_MISSING_HANDLER_FLAG]     = { "missing_handler_flag",     SEV_SILENT,  "async ObjC method lacks SDK_FOREIGN_ASYNC_OF_HANDLER" },
    [ISS_BAD_HANDLER_INDEX]        = { "bad_handler_index",        SEV_SILENT,  "handler_param out of bounds or UINT32_MAX" },
    [ISS_HANDLER_NOT_BLOCK]        = { "handler_not_block",        SEV_SILENT,  "handler_param encoding is not @?" },
    [ISS_HANDLER_INNER]            = { "handler_inner",            SEV_INFO,    "completion handler is not the last parameter" },
    [ISS_ASYNC_NONVOID_OBJC_RET]   = { "async_nonvoid_objc_ret",   SEV_SILENT,  "async method has non-void ObjC return type" },
    [ISS_ASYNC_UNSUPPORTED_FLAG]   = { "async_unsupported_flag",   SEV_REFUSED, "SDK_FOREIGN_HANDLER_UNSUPPORTED set (refused)" },
    [ISS_ASYNC_MISSING_BOOL_FLAG]  = { "async_missing_bool_flag",  SEV_SILENT,  "async throws handler starts with Bool, missing HANDLER_FLAG_BOOL" },
    [ISS_ASYNC_BOOL_WITH_VALUE]    = { "async_bool_with_value",    SEV_SILENT,  "HANDLER_FLAG_BOOL with non-Void result (3+ arg handler)" },
    [ISS_ASYNC_BOOL_BAD_PARAM0]    = { "async_bool_bad_param0",    SEV_SILENT,  "HANDLER_FLAG_BOOL but handler param 0 is not Bool" },
    [ISS_ASYNC_ARITY_MISMATCH]     = { "async_arity_mismatch",     SEV_SILENT,  "async result arity != completion handler value arity" },
    [ISS_ASYNC_THROW_WITHOUT_ERR]  = { "async_throw_without_err",  SEV_SILENT,  "async throws but handler has no Error param" },
    [ISS_ASYNC_NOTHROW_WITH_ERR]   = { "async_nothrow_with_err",   SEV_INFO,    "async (nothrow) but handler has Error param (Result/value)" },
    [ISS_ASYNC_INNER_ERR_PARAM]    = { "async_inner_err_param",    SEV_SILENT,  "handler Error param is not the last parameter" },
    [ISS_ASYNC_HANDLER_NONVOID]    = { "async_handler_nonvoid",    SEV_SILENT,  "completion handler returns non-Void" },
    [ISS_ASYNC_HANDLER_TYPE_MISMATCH] = { "async_handler_type_mismatch", SEV_SILENT, "handler param type mismatches async result type" },
    [ISS_ASYNC_HANDLER_RESULT_OPT] = { "async_handler_result_opt", SEV_INFO,    "async throws non-optional vs handler non-optional (or inverse)" },
    [ISS_ASYNC_HANDLER_NO_SIBLING] = { "async_handler_no_sibling", SEV_INFO,    "async method has no matching completion-handler sibling" },
    [ISS_ASYNC_FLAG_BOOL_OK]       = { "async_flag_bool_ok",       SEV_INFO,    "verified HANDLER_FLAG_BOOL (2-arg Void)" },
    [ISS_ASYNC_FLAG_TRUE_OK]       = { "async_flag_true_ok",       SEV_INFO,    "verified HANDLER_FLAG_BOOL | HANDLER_FLAG_TRUE" },
    [ISS_PROP_ENC_MISSING]         = { "prop_enc_missing",         SEV_INFO,    "ObjC property has empty getter encoding" },
    [ISS_PROP_TYPE_MISMATCH]       = { "prop_type_mismatch",       SEV_SILENT,  "ObjC property encoding mismatches Swift type" },
    [ISS_PTR_UNSEEN_INNER]         = { "ptr_unseen_inner",         SEV_REFUSED, "pointer-returning method/prop lacks SDK_FOREIGN_POINTER_SEEN" },
    [ISS_RETAIN_OWNERSHIP_ODD]     = { "retain_ownership_odd",     SEV_INFO,    "RETAINED flag disagrees with selector family (may be ns_returns_retained)" },
    [ISS_CFUNC_SELF_OOB]           = { "cfunc_self_oob",           SEV_SILENT,  "C function SELF_PARAM offset out of range" },
    [ISS_CFUNC_ERROR_FLAG]         = { "cfunc_error_flag",         SEV_INFO,    "C function has SDK_FOREIGN_ERROR_PARAM" },
    [ISS_CFUNC_ASYNC_FLAG]         = { "cfunc_async_flag",         SEV_INFO,    "C function has SDK_FOREIGN_ASYNC_OF_HANDLER" },
    [ISS_CFUNC_ARITY_MISMATCH]     = { "cfunc_arity_mismatch",     SEV_SILENT,  "C function c_type arity != Swift param count" },
};

/* ---- ObjC Type Encoding Parser ---- */

typedef struct EncType {
    char code;       /* first non-qualifier char: v,B,c,C,s,S,i,I,l,L,q,Q,f,d,D,@,#,:,^,*,{,(,[,? */
    bool is_block;   /* @? */
    bool is_ptr_obj; /* ^@ */
    bool is_const;   /* leading 'r' */
    char raw_ptr[4]; /* e.g. "^@" or "^v" */
    const char *start;
    size_t len;
} EncType;

typedef struct EncMethod {
    EncType ret;
    EncType args[MAX_ENC_ARGS];
    uint32_t arg_count;
    bool ok;
    bool overflow;
    bool simd_fused;   /* Clang omitted a SIMD vector code and fused two offset numbers (offset > frame_size) */
} EncMethod;

static bool is_qual(char c) {
    return c == 'r' || c == 'n' || c == 'N' || c == 'o' || c == 'O' ||
           c == 'R' || c == 'V' || c == 'A' || c == 'j';
}

static const char *skip_one_enc(const char *p, EncType *out, int depth) {
    if (!p || !*p || depth > MAX_TYPE_DEPTH) return NULL;
    EncType info = {0};
    info.start = p;
    while (is_qual(*p)) {
        if (*p == 'r') info.is_const = true;
        p++;
    }
    if (!*p) return NULL;
    info.code = *p++;
    switch (info.code) {
    case '@':
        if (*p == '?') { info.is_block = true; p++; }
        else if (*p == '"') {
            p++;
            while (*p && *p != '"') p++;
            if (*p != '"') return NULL;
            p++;
        }
        break;
    case '^': {
        EncType inner = {0};
        const char *q = p;
        while (is_qual(*q)) q++;
        if (*q == '@') info.is_ptr_obj = true;
        info.raw_ptr[0] = '^';
        info.raw_ptr[1] = *q;
        if (*q == 'v' || *q == '{' || *q == '(' || *q == '[') {
            /* skip inner */
        }
        p = skip_one_enc(p, &inner, depth + 1);
        if (!p) return NULL;
        break;
    }
    case '{': {
        int d = 1;
        while (*p && d > 0) {
            if (*p == '{') d++;
            else if (*p == '}') d--;
            p++;
        }
        if (d != 0) return NULL;
        break;
    }
    case '(': {
        int d = 1;
        while (*p && d > 0) {
            if (*p == '(') d++;
            else if (*p == ')') d--;
            p++;
        }
        if (d != 0) return NULL;
        break;
    }
    case '[': {
        while (isdigit((unsigned char)*p)) p++;
        EncType elem = {0};
        p = skip_one_enc(p, &elem, depth + 1);
        if (!p || *p != ']') return NULL;
        p++;
        break;
    }
    case 'b':
        while (isdigit((unsigned char)*p)) p++;
        break;
    case 'v': case 'B': case 'c': case 'C': case 's': case 'S':
    case 'i': case 'I': case 'l': case 'L': case 'q': case 'Q':
    case 'f': case 'd': case 'D': case '#': case ':': case '*': case '?':
    case 't': case 'T': /* 128-bit int */
        break;
    default:
        return NULL;
    }
    info.len = (size_t)(p - info.start);
    if (out) *out = info;
    return p;
}

static EncMethod parse_objc_encoding(const char *enc) {
    EncMethod m = {0};
    if (!enc || !*enc) return m;
    const char *p = skip_one_enc(enc, &m.ret, 0);
    if (!p) return m;
    /* optional frame size digits */
    uint64_t frame_size = 0;
    bool has_frame = false;
    while (isdigit((unsigned char)*p)) { frame_size = frame_size * 10u + (uint64_t)(*p++ - '0'); has_frame = true; }
    uint32_t idx = 0;
    while (*p) {
        EncType t = {0};
        p = skip_one_enc(p, &t, 0);
        if (!p) return m;
        /* optional sign + stack offset digits */
        bool neg = (*p == '-' || *p == '+');
        if (neg) p++;
        uint64_t off = 0;
        bool has_off = false;
        while (isdigit((unsigned char)*p)) { off = off * 10u + (uint64_t)(*p++ - '0'); has_off = true; }
        if (has_frame && has_off && !neg && off > frame_size && frame_size > 0) m.simd_fused = true;
        if (idx >= 2) {
            uint32_t ai = idx - 2;
            if (ai < MAX_ENC_ARGS) m.args[ai] = t;
            else m.overflow = true;
            m.arg_count = ai + 1;
        }
        idx++;
    }
    if (idx < 2) return m;
    m.ok = true;
    return m;
}

/* Clang's getDeclObjCTypeEncoding omits SIMD vector types, leaving bare frame/offset digits
 * like `24@0:8Q16`, `v40@0:816d32`, or `^16`. Detect those precisely so real parse errors stand out. */
static bool looks_like_clang_simd_encoding(const char *enc) {
    if (!enc || !*enc) return false;
    if (isdigit((unsigned char)enc[0]) && strstr(enc, "@0:8") != NULL) return true;
    if (enc[0] == '^' && isdigit((unsigned char)enc[1]) && strstr(enc, "@0:8") != NULL) return true;
    const char *after_cmd = strstr(enc, "@0:8");
    if (!after_cmd) return false;
    after_cmd += 4;
    if (isdigit((unsigned char)*after_cmd)) return true;
    for (const char *p = after_cmd; *p; p++) {
        if (*p == '^' && isdigit((unsigned char)p[1])) return true;
    }
    return false;
}

static uint32_t count_colons(const char *s) {
    uint32_t n = 0;
    for (; s && *s; s++) n += (*s == ':');
    return n;
}

/* ---- AST Type Helpers ---- */

static const AstType *unwrap_attr(const AstType *t) {
    int guard = 0;
    while (t && t->kind == TYPE_ATTRIBUTED && guard++ < 16) t = t->as.attributed.inner;
    return t;
}

static bool is_optional_ast(const AstType *t, const AstType **inner_out) {
    t = unwrap_attr(t);
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) {
        if (inner_out) *inner_out = unwrap_attr(t->as.unary.inner);
        return true;
    }
    if (t->kind == TYPE_NAMED && t->as.named.generic_arg_count == 1 &&
        (sv_eq_cstr(t->as.named.name.name, "Optional"))) {
        if (inner_out) *inner_out = unwrap_attr(t->as.named.generic_args[0]);
        return true;
    }
    return false;
}

static const AstType *strip_opt(const AstType *t, bool *was_opt) {
    bool opt = false;
    const AstType *inner = NULL;
    t = unwrap_attr(t);
    if (is_optional_ast(t, &inner)) { opt = true; t = inner; }
    if (was_opt) *was_opt = opt;
    return t;
}

static bool is_named(const AstType *t, const char *name) {
    t = unwrap_attr(t);
    return t && t->kind == TYPE_NAMED && sv_eq_cstr(t->as.named.name.name, name);
}

static bool is_void_ast(const AstType *t) {
    t = unwrap_attr(t);
    if (!t) return true;
    if (t->kind == TYPE_TUPLE && t->as.tuple.elem_count == 0) return true;
    return is_named(t, "Void");
}

static bool is_bool_ast(const AstType *t) {
    t = unwrap_attr(t);
    return is_named(t, "Bool") || is_named(t, "ObjCBool") || is_named(t, "DarwinBoolean");
}

static bool is_error_ast(const AstType *t) {
    t = unwrap_attr(t);
    if (!t) return false;
    if (t->kind == TYPE_EXISTENTIAL) t = unwrap_attr(t->as.unary.inner);
    if (is_named(t, "Error") || is_named(t, "NSError")) return true;
    return false;
}

static bool is_opt_error_ast(const AstType *t) {
    bool opt = false;
    const AstType *inner = strip_opt(t, &opt);
    return opt && is_error_ast(inner);
}

static bool is_any_ast(const AstType *t) {
    t = unwrap_attr(t);
    if (!t) return false;
    if (t->kind == TYPE_COMPOSITION && t->as.comp.type_count == 0) return true;
    return is_named(t, "Any") || is_named(t, "AnyObject");
}

static bool is_selector_ast(const AstType *t) {
    bool opt = false;
    t = strip_opt(t, &opt);
    return is_named(t, "Selector");
}

static bool is_pointer_ast(const AstType *t) {
    bool opt = false;
    t = strip_opt(t, &opt);
    if (!t || t->kind != TYPE_NAMED) return false;
    StrView n = t->as.named.name.name;
    return sv_eq_cstr(n, "UnsafePointer") || sv_eq_cstr(n, "UnsafeMutablePointer") ||
           sv_eq_cstr(n, "UnsafeRawPointer") || sv_eq_cstr(n, "UnsafeMutableRawPointer") ||
           sv_eq_cstr(n, "OpaquePointer") || sv_eq_cstr(n, "AutoreleasingUnsafeMutablePointer") ||
           sv_eq_cstr(n, "Unmanaged") || sv_eq_cstr(n, "CVaListPointer");
}

static int scalar_int_width(const AstType *t) {
    t = unwrap_attr(t);
    if (!t || t->kind != TYPE_NAMED) return 0;
    StrView n = t->as.named.name.name;
    if (sv_eq_cstr(n, "Int8") || sv_eq_cstr(n, "UInt8") || sv_eq_cstr(n, "CChar") || sv_eq_cstr(n, "CUnsignedChar") || sv_eq_cstr(n, "CSignedChar")) return 1;
    if (sv_eq_cstr(n, "Int16") || sv_eq_cstr(n, "UInt16") || sv_eq_cstr(n, "CShort") || sv_eq_cstr(n, "CUnsignedShort")) return 2;
    if (sv_eq_cstr(n, "Int32") || sv_eq_cstr(n, "UInt32") || sv_eq_cstr(n, "CInt") || sv_eq_cstr(n, "CUnsignedInt")) return 4;
    if (sv_eq_cstr(n, "Int64") || sv_eq_cstr(n, "UInt64") || sv_eq_cstr(n, "Int") || sv_eq_cstr(n, "UInt") ||
        sv_eq_cstr(n, "CLong") || sv_eq_cstr(n, "CUnsignedLong") || sv_eq_cstr(n, "CLongLong") || sv_eq_cstr(n, "CUnsignedLongLong")) return 8;
    return 0;
}

static bool is_float_ast(const AstType *t) {
    t = unwrap_attr(t);
    if (!t || t->kind != TYPE_NAMED) return false;
    StrView n = t->as.named.name.name;
    return sv_eq_cstr(n, "Float") || sv_eq_cstr(n, "Double") || sv_eq_cstr(n, "CGFloat") ||
           sv_eq_cstr(n, "Float16") || sv_eq_cstr(n, "Float32") || sv_eq_cstr(n, "Float64") ||
           sv_eq_cstr(n, "CFloat") || sv_eq_cstr(n, "CDouble") || sv_eq_cstr(n, "CLongDouble");
}

static bool is_swift_primitive_scalar(const AstType *t) {
    t = unwrap_attr(t);
    return is_bool_ast(t) || scalar_int_width(t) > 0 || is_float_ast(t);
}

static bool is_class_or_obj_decl(SdkImage *img, SdkDeclId id) {
    if (!id) return false;
    SdkDecl d;
    if (!sdk_decl(img, id, &d)) return false;
    return d.kind == DECL_CLASS || d.kind == DECL_ACTOR || d.kind == DECL_PROTOCOL;
}

static bool is_func_or_alias_to_func(SdkImage *img, const AstType *t) {
    int guard = 0;
    while (t && guard++ < 16) {
        bool opt = false;
        t = strip_opt(t, &opt);
        if (!t) return false;
        if (t->kind == TYPE_FUNC) return true;
        if (t->kind != TYPE_NAMED) return false;
        SdkDeclId id = sdk_type_decl(img, t);
        if (!id) return false;
        SdkDecl d;
        if (!sdk_decl(img, id, &d) || d.kind != DECL_TYPEALIAS) return false;
        const AstDecl *ast = sdk_ast(img, id);
        if (!ast || ast->kind != DECL_TYPEALIAS) return false;
        t = ast->as.alias_decl.aliased_type;
    }
    return false;
}

static bool is_bridged_value_name(StrView n) {
    static const char *const names[] = {
        "String", "Array", "Dictionary", "Set", "Data", "Date", "URL", "UUID", "Decimal",
        "IndexPath", "IndexSet", "Locale", "Calendar", "TimeZone", "Measurement",
        "DateComponents", "DateInterval", "URLRequest", "URLComponents", "URLQueryItem",
        "CharacterSet", "Notification", "PersonNameComponents", "AffineTransform",
        "AttributeContainer", "AttributedString", "Error", "NSError", "AnyHashable",
        "NSString", "NSNumber", "NSArray", "NSDictionary", "NSSet", "NSData", "NSDate",
        "NSURL", "NSUUID", "NSDecimalNumber", "NSValue", "NSIndexPath", "NSIndexSet",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (sv_eq_cstr(n, names[i])) return true;
    }
    return false;
}

/* Follow typealias chains up to a depth limit */
static SdkDeclId resolve_decl_alias(SdkImage *img, const AstType *t) {
    SdkDeclId id = sdk_type_decl(img, t);
    int guard = 0;
    while (id && guard++ < 16) {
        SdkDecl d;
        if (!sdk_decl(img, id, &d) || d.kind != DECL_TYPEALIAS) break;
        SdkDeclId next = sdk_alias_target(img, id);
        if (!next || next == id) break;
        id = next;
    }
    return id;
}

static const char *decl_name_str(SdkImage *img, SdkDeclId id) {
    SdkDecl d;
    if (!id || !sdk_decl(img, id, &d)) return "";
    return d.name;
}

static bool type_name_matches(SdkImage *img, const AstType *a, const AstType *b) {
    a = unwrap_attr(a);
    b = unwrap_attr(b);
    if (!a || !b) return false;
    if (a->kind == TYPE_OPTIONAL || a->kind == TYPE_IUO) a = unwrap_attr(a->as.unary.inner);
    if (b->kind == TYPE_OPTIONAL || b->kind == TYPE_IUO) b = unwrap_attr(b->as.unary.inner);
    if (a->kind == TYPE_NAMED && b->kind == TYPE_NAMED) {
        if (sv_eq(a->as.named.name.name, b->as.named.name.name)) return true;
        SdkDeclId da = resolve_decl_alias(img, a), db = resolve_decl_alias(img, b);
        if (da && db && da == db) return true;
        /* Ignore Int vs UInt (NSUInteger -> Int bridging in Swift!) */
        if ((sv_eq_cstr(a->as.named.name.name, "Int") || sv_eq_cstr(a->as.named.name.name, "UInt")) &&
            (sv_eq_cstr(b->as.named.name.name, "Int") || sv_eq_cstr(b->as.named.name.name, "UInt"))) return true;
        /* NSString / String, etc. */
        if ((sv_eq_cstr(a->as.named.name.name, "String") && sv_eq_cstr(b->as.named.name.name, "NSString")) ||
            (sv_eq_cstr(b->as.named.name.name, "String") && sv_eq_cstr(a->as.named.name.name, "NSString"))) return true;
        if ((sv_eq_cstr(a->as.named.name.name, "Data") && sv_eq_cstr(b->as.named.name.name, "NSData")) ||
            (sv_eq_cstr(b->as.named.name.name, "Data") && sv_eq_cstr(a->as.named.name.name, "NSData"))) return true;
        if (da && db) {
            const char *na = decl_name_str(img, da), *nb = decl_name_str(img, db);
            if (*na && strcmp(na, nb) == 0) return true;
        }
        return false;
    }
    if (a->kind == b->kind) return true;
    return false;
}

static uint32_t ast_tuple_arity(const AstType *t) {
    t = unwrap_attr(t);
    if (!t) return 0;
    if (is_void_ast(t)) return 0;
    if (t->kind == TYPE_TUPLE) return t->as.tuple.elem_count;
    return 1;
}

static const AstType *ast_tuple_elem(const AstType *t, uint32_t i) {
    t = unwrap_attr(t);
    if (t && t->kind == TYPE_TUPLE && i < t->as.tuple.elem_count) return t->as.tuple.elems[i].type;
    return t;
}

static bool is_generic_or_self_type(SdkImage *img, const AstType *t) {
    t = unwrap_attr(t);
    if (!t) return false;
    if (t->kind == TYPE_OPTIONAL || t->kind == TYPE_IUO) t = unwrap_attr(t->as.unary.inner);
    if (!t || t->kind != TYPE_NAMED) return false;
    if (sv_eq_cstr(t->as.named.name.name, "Self")) return true;
    return sdk_type_decl(img, t) == SDK_NONE && !is_swift_primitive_scalar(t) &&
           !is_selector_ast(t) && !is_pointer_ast(t) && !is_any_ast(t);
}

/* ---- Verifier State ---- */

typedef struct Verify {
    SdkImage *img;
    uint32_t counts[ISS_COUNT];
    uint32_t max_examples;
    int only_category;  /* -1 = all */
    bool show_all;
    bool json_summary;
    uint32_t total_clang;
    uint32_t total_methods;
    uint32_t total_async;
    uint32_t total_throws;
    uint32_t total_props;
    uint32_t total_cfuncs;
    char mod_buf[128];
} Verify;

static const char *mod_name(SdkImage *img, SdkModuleId id) {
    SdkModule m;
    return sdk_module(img, id, &m) ? m.name : "?";
}

static const char *owner_name(SdkImage *img, SdkDeclId nominal) {
    SdkDecl d;
    if (!nominal || !sdk_decl(img, nominal, &d)) return "";
    return d.name;
}

static void report(Verify *v, IssueKind kind, SdkDeclId id, const SdkDecl *d, const char *detail) {
    v->counts[kind]++;
    if (v->json_summary) return;
    if (v->only_category >= 0 && (int)kind != v->only_category) return;
    if (!v->show_all && v->counts[kind] > v->max_examples) return;
    const char *m = mod_name(v->img, d->module);
    const char *ow = owner_name(v->img, d->nominal);
    if (ow && *ow) {
        fprintf(stdout, "[%s] %s.%s.%s (id=%u): %s\n",
                issue_meta[kind].name, m, ow, d->full_name, id, detail ? detail : "");
    } else {
        fprintf(stdout, "[%s] %s.%s (id=%u): %s\n",
                issue_meta[kind].name, m, d->full_name, id, detail ? detail : "");
    }
}

/* Check if selector family implies retained result (+1) */
static bool selector_is_retained_family(const char *sel) {
    static const char *const fams[] = { "alloc", "copy", "mutableCopy", "new" };
    if (!sel) return false;
    while (*sel == '_') sel++;
    for (size_t i = 0; i < sizeof(fams) / sizeof(fams[0]); i++) {
        size_t n = strlen(fams[i]);
        if (strncmp(sel, fams[i], n) == 0 && (sel[n] == '\0' || !islower((unsigned char)sel[n]))) return true;
    }
    return false;
}

static void format_ast_type(const AstType *t, char *buf, size_t cap) {
    if (!cap) return;
    buf[0] = '\0';
    if (!t) { snprintf(buf, cap, "<null>"); return; }
    t = unwrap_attr(t);
    switch (t->kind) {
    case TYPE_NAMED:
        snprintf(buf, cap, "%.*s%s", (int)t->as.named.name.name.len, t->as.named.name.name.ptr,
                 t->as.named.generic_arg_count ? "<...>" : "");
        break;
    case TYPE_OPTIONAL: {
        char inner[96];
        format_ast_type(t->as.unary.inner, inner, sizeof(inner));
        snprintf(buf, cap, "%s?", inner);
        break;
    }
    case TYPE_IUO: {
        char inner[96];
        format_ast_type(t->as.unary.inner, inner, sizeof(inner));
        snprintf(buf, cap, "%s!", inner);
        break;
    }
    case TYPE_TUPLE:
        snprintf(buf, cap, "(%u-tuple)", t->as.tuple.elem_count);
        break;
    case TYPE_FUNC:
        snprintf(buf, cap, "(%u-arg fn)", t->as.func.param_count);
        break;
    case TYPE_EXISTENTIAL: {
        char inner[96];
        format_ast_type(t->as.unary.inner, inner, sizeof(inner));
        snprintf(buf, cap, "any %s", inner);
        break;
    }
    case TYPE_COMPOSITION:
        snprintf(buf, cap, "%s", t->as.comp.type_count ? "P&Q" : "Any");
        break;
    case TYPE_METATYPE:
        snprintf(buf, cap, "T.Type");
        break;
    default:
        snprintf(buf, cap, "kind%d", (int)t->kind);
        break;
    }
}

/* Check a single ObjC encoding slot against a Swift AstType */
static void check_enc_vs_ast(Verify *v, SdkDeclId id, const SdkDecl *d, const EncType *enc,
                             const AstType *swift_ty, const char *where) {
    if (!enc || !swift_ty) return;
    bool opt = false;
    const AstType *t = strip_opt(swift_ty, &opt);
    if (!t || is_generic_or_self_type(v->img, swift_ty)) return;

    char tbuf[128], detail[256];
    format_ast_type(swift_ty, tbuf, sizeof(tbuf));

    /* Resolve typealiases for structural checks */
    SdkDeclId decl_id = resolve_decl_alias(v->img, t);
    bool is_class = is_class_or_obj_decl(v->img, decl_id);
    bool is_enum = false, is_struct = false;
    if (decl_id) {
        SdkDecl td;
        if (sdk_decl(v->img, decl_id, &td)) {
            is_enum = td.kind == DECL_ENUM;
            is_struct = td.kind == DECL_STRUCT;
        }
    }
    bool is_bridged = (t->kind == TYPE_NAMED && is_bridged_value_name(t->as.named.name.name));
    bool is_any = is_any_ast(t);
    bool is_exist = (t->kind == TYPE_EXISTENTIAL || t->kind == TYPE_COMPOSITION);
    bool is_meta = (t->kind == TYPE_METATYPE);
    bool is_ptr = is_pointer_ast(t);
    bool is_fn = (t->kind == TYPE_FUNC) || is_func_or_alias_to_func(v->img, swift_ty);
    bool is_sel = is_selector_ast(t);
    bool is_bool = is_bool_ast(t);
    int int_w = scalar_int_width(t);
    bool is_flt = is_float_ast(t);

    /* Unwrap typedef/struct raw integer if needed: skip strict check on arbitrary structs/enums */
    if (enc->code == 'B') {
        if (!is_bool && (is_class || is_ptr || is_fn || is_sel || is_exist || is_meta)) {
            snprintf(detail, sizeof(detail), "%s: enc=B swift=%s", where, tbuf);
            report(v, ISS_TYPE_BOOL_VS_PTR, id, d, detail);
        }
    } else if (enc->is_block) {
        if (!is_fn && !is_any && !is_exist && !is_class && !is_ptr && !is_named(t, "AnyObject")) {
            snprintf(detail, sizeof(detail), "%s: enc=@? swift=%s", where, tbuf);
            report(v, ISS_TYPE_BLOCK_MISMATCH, id, d, detail);
        }
    } else if (enc->code == '@' || enc->code == '#' || enc->code == '^' || enc->code == '*') {
        if (is_swift_primitive_scalar(t) && !is_bridged && !is_named(t, "AnyHashable")) {
            /* Exception: ^v or ^T could never be Swift Bool/Int directly, only UnsafePointer */
            snprintf(detail, sizeof(detail), "%s: enc=%c swift=%s", where, enc->code, tbuf);
            report(v, ISS_TYPE_PTR_VS_SCALAR, id, d, detail);
        }
    } else if (enc->code == ':') {
        if (!is_sel && !is_any && !is_ptr && !is_named(t, "NSString")) {
            /* Some headers pass SEL through bridged or OpaquePointer */
            snprintf(detail, sizeof(detail), "%s: enc=: swift=%s", where, tbuf);
            report(v, ISS_TYPE_SEL_MISMATCH, id, d, detail);
        }
    } else if (enc->code == '{' || enc->code == '(') {
        if (is_class || is_ptr || is_meta) {
            snprintf(detail, sizeof(detail), "%s: enc=%c... swift=%s", where, enc->code, tbuf);
            report(v, ISS_TYPE_RECORD_MISMATCH, id, d, detail);
        }
    } else if (enc->code == 'f' || enc->code == 'd' || enc->code == 'D') {
        if (!is_flt && !is_enum && !is_struct && !is_any && !is_exist) {
            snprintf(detail, sizeof(detail), "%s: enc=%c swift=%s", where, enc->code, tbuf);
            report(v, ISS_TYPE_FLOAT_MISMATCH, id, d, detail);
        }
    } else if (enc->code == 'c' || enc->code == 'C' || enc->code == 's' || enc->code == 'S' ||
               enc->code == 'i' || enc->code == 'I' || enc->code == 'l' || enc->code == 'L' ||
               enc->code == 'q' || enc->code == 'Q') {
        /* Note: 'c' can be ObjC BOOL on older platforms, 'i'/'q' can be enum/OptionSet/NSInteger */
        if (is_class || is_fn || is_sel || is_meta) {
            snprintf(detail, sizeof(detail), "%s: enc=%c swift=%s", where, enc->code, tbuf);
            report(v, ISS_TYPE_PTR_VS_SCALAR, id, d, detail);
        } else if (int_w > 0 && !is_bool) {
            int enc_w = (enc->code == 'c' || enc->code == 'C') ? 1 :
                        (enc->code == 's' || enc->code == 'S') ? 2 :
                        (enc->code == 'i' || enc->code == 'I') ? 4 : 8;
            if (enc_w != int_w && !(enc_w == 4 && int_w == 8 && (enc->code == 'l' || enc->code == 'L'))) {
                snprintf(detail, sizeof(detail), "%s: enc=%c (%dB) swift=%s (%dB)", where, enc->code, enc_w, tbuf, int_w);
                report(v, ISS_TYPE_INT_WIDTH_MISMATCH, id, d, detail);
            }
        }
    }
    (void)is_bridged;
    (void)is_struct;
}

/* Find the sibling non-async completion-handler method for an async ObjC method */
static SdkDeclId find_handler_sibling(SdkImage *img, SdkDeclId async_id, const SdkDecl *async_d,
                                      const SdkForeign *async_f) {
    if (!async_f->selector || !*async_f->selector) return SDK_NONE;
    SdkIds same = sdk_by_selector(img, sv_from_cstr(async_f->selector));
    bool want_static = (async_d->flags & SDK_DECL_STATIC) != 0;
    SdkDeclId fallback = SDK_NONE;
    for (uint32_t i = 0; i < same.count; i++) {
        SdkDeclId cid = same.ids[i];
        if (cid == async_id) continue;
        SdkDecl cd;
        SdkForeign cf;
        if (!sdk_decl(img, cid, &cd) || !sdk_foreign(img, cid, &cf)) continue;
        if (cd.nominal != async_d->nominal) continue;
        if (cd.kind != async_d->kind) continue;
        if (((cd.flags & SDK_DECL_STATIC) != 0) != want_static) continue;
        if (cd.mods & MOD_ASYNC) continue;
        if (cf.kind != SDK_FOREIGN_OBJC_METHOD) continue;
        if (cd.module == async_d->module) return cid;
        if (!fallback) fallback = cid;
    }
    return fallback;
}

/* Cross-check an async method against its sibling completion-handler method */
static void check_async_sibling(Verify *v, SdkDeclId id, const SdkDecl *d, const SdkForeign *f,
                                const AstDecl *ast, const EncMethod *em) {
    (void)em;
    char detail[384];
    bool is_throws = (d->mods & MOD_THROWS) != 0;
    const AstType *ret_ty = ast ? ast->as.func_decl.ret_type : NULL;
    uint32_t res_arity = ast_tuple_arity(ret_ty);
    bool flag_bool = (f->flags & SDK_FOREIGN_HANDLER_FLAG_BOOL) != 0;
    bool flag_true = (f->flags & SDK_FOREIGN_HANDLER_FLAG_TRUE) != 0;
    bool flag_unsup = (f->flags & SDK_FOREIGN_HANDLER_UNSUPPORTED) != 0;

    if (flag_unsup) {
        snprintf(detail, sizeof(detail), "sel=%s flags=0x%x", f->selector, f->flags);
        report(v, ISS_ASYNC_UNSUPPORTED_FLAG, id, d, detail);
    }

    SdkDeclId sib_id = find_handler_sibling(v->img, id, d, f);
    if (!sib_id) {
        /* Try scanning all members of nominal if selector table misses (e.g. private/spi) */
        snprintf(detail, sizeof(detail), "sel=%s handler_param=%u throws=%d ret_arity=%u flags=0x%x",
                 f->selector, f->handler_param, is_throws, res_arity, f->flags);
        report(v, ISS_ASYNC_HANDLER_NO_SIBLING, id, d, detail);
        return;
    }

    const AstDecl *sib_ast = sdk_ast(v->img, sib_id);
    if (!sib_ast || (sib_ast->kind != DECL_FUNC && sib_ast->kind != DECL_INIT)) return;
    if (f->handler_param >= sib_ast->as.func_decl.param_count) {
        snprintf(detail, sizeof(detail), "sel=%s handler_param=%u >= sib_params=%u",
                 f->selector, f->handler_param, sib_ast->as.func_decl.param_count);
        report(v, ISS_BAD_HANDLER_INDEX, id, d, detail);
        return;
    }

    const AstType *ht_raw = sib_ast->as.func_decl.params[f->handler_param].type;
    bool h_opt = false;
    const AstType *ht = strip_opt(ht_raw, &h_opt);
    /* Unwrap typealias like NSItemProvider.CompletionHandler */
    int hguard = 0;
    while (ht && ht->kind == TYPE_NAMED && hguard++ < 16) {
        SdkDeclId tid = sdk_type_decl(v->img, ht);
        if (!tid) break;
        SdkDecl td;
        if (!sdk_decl(v->img, tid, &td) || td.kind != DECL_TYPEALIAS) break;
        const AstDecl *tast = sdk_ast(v->img, tid);
        if (!tast || tast->kind != DECL_TYPEALIAS) break;
        ht = strip_opt(tast->as.alias_decl.aliased_type, &h_opt);
    }
    if (!ht || ht->kind != TYPE_FUNC) {
        char buf[96];
        format_ast_type(ht_raw, buf, sizeof(buf));
        snprintf(detail, sizeof(detail), "sel=%s sib handler param %u is %s", f->selector, f->handler_param, buf);
        report(v, ISS_HANDLER_NOT_BLOCK, id, d, detail);
        return;
    }

    if (!is_void_ast(ht->as.func.ret_type)) {
        char buf[96];
        format_ast_type(ht->as.func.ret_type, buf, sizeof(buf));
        snprintf(detail, sizeof(detail), "sel=%s handler returns %s", f->selector, buf);
        report(v, ISS_ASYNC_HANDLER_NONVOID, id, d, detail);
    }

    uint32_t hp_count = ht->as.func.param_count;
    bool last_is_err = hp_count > 0 && is_opt_error_ast(ht->as.func.params[hp_count - 1]);
    int inner_err_idx = -1;
    for (uint32_t i = 0; i + 1 < hp_count; i++) {
        if (is_opt_error_ast(ht->as.func.params[i])) inner_err_idx = (int)i;
    }
    if (inner_err_idx >= 0) {
        snprintf(detail, sizeof(detail), "sel=%s error at handler param %d of %u",
                 f->selector, inner_err_idx, hp_count);
        report(v, ISS_ASYNC_INNER_ERR_PARAM, id, d, detail);
    }

    if (is_throws && !last_is_err) {
        snprintf(detail, sizeof(detail), "sel=%s hp_count=%u throws=1 last_is_err=0", f->selector, hp_count);
        report(v, ISS_ASYNC_THROW_WITHOUT_ERR, id, d, detail);
        return;
    }
    if (!is_throws && last_is_err) {
        snprintf(detail, sizeof(detail), "sel=%s hp_count=%u throws=0 res_arity=%u", f->selector, hp_count, res_arity);
        report(v, ISS_ASYNC_NOTHROW_WITH_ERR, id, d, detail);
        return;
    }

    uint32_t val_count = hp_count - (is_throws ? 1u : 0u);
    if (flag_bool) {
        if (val_count == 0 || !is_bool_ast(ht->as.func.params[0])) {
            char b0[64] = "";
            if (val_count > 0) format_ast_type(ht->as.func.params[0], b0, sizeof(b0));
            snprintf(detail, sizeof(detail), "sel=%s val_count=%u p0=%s", f->selector, val_count, b0);
            report(v, ISS_ASYNC_BOOL_BAD_PARAM0, id, d, detail);
            return;
        }
        if (val_count - 1 != res_arity) {
            snprintf(detail, sizeof(detail), "sel=%s FLAG_BOOL val_count=%u res_arity=%u",
                     f->selector, val_count, res_arity);
            report(v, ISS_ASYNC_ARITY_MISMATCH, id, d, detail);
            return;
        }
        if (res_arity > 0) {
            char rbuf[96];
            format_ast_type(ret_ty, rbuf, sizeof(rbuf));
            snprintf(detail, sizeof(detail), "sel=%s FLAG_BOOL%s val_count=%u ret=%s",
                     f->selector, flag_true ? "|TRUE" : "", val_count, rbuf);
            report(v, ISS_ASYNC_BOOL_WITH_VALUE, id, d, detail);
            return;
        }
        if (flag_true) report(v, ISS_ASYNC_FLAG_TRUE_OK, id, d, f->selector);
        else report(v, ISS_ASYNC_FLAG_BOOL_OK, id, d, f->selector);
        return;
    }

    /* No HANDLER_FLAG_BOOL set */
    if (val_count != res_arity) {
        if (is_throws && val_count == res_arity + 1 && is_bool_ast(ht->as.func.params[0])) {
            char rbuf[96];
            format_ast_type(ret_ty, rbuf, sizeof(rbuf));
            snprintf(detail, sizeof(detail), "sel=%s hp_count=%u ret=%s (missing HANDLER_FLAG_BOOL!)",
                     f->selector, hp_count, rbuf);
            report(v, ISS_ASYNC_MISSING_BOOL_FLAG, id, d, detail);
        } else {
            char rbuf[96], p0buf[64] = "";
            format_ast_type(ret_ty, rbuf, sizeof(rbuf));
            if (val_count > 0) format_ast_type(ht->as.func.params[0], p0buf, sizeof(p0buf));
            snprintf(detail, sizeof(detail), "sel=%s val_count=%u res_arity=%u throws=%d p0=%s ret=%s",
                     f->selector, val_count, res_arity, is_throws, p0buf, rbuf);
            report(v, ISS_ASYNC_ARITY_MISMATCH, id, d, detail);
        }
        return;
    }

    /* Compare element types when arity matches */
    for (uint32_t i = 0; i < val_count; i++) {
        const AstType *hp = ht->as.func.params[i];
        const AstType *rt = ast_tuple_elem(ret_ty, i);
        if (!type_name_matches(v->img, hp, rt)) {
            char hb[96], rb[96];
            format_ast_type(hp, hb, sizeof(hb));
            format_ast_type(rt, rb, sizeof(rb));
            snprintf(detail, sizeof(detail), "sel=%s part[%u]: handler=%s async_ret=%s",
                     f->selector, i, hb, rb);
            report(v, ISS_ASYNC_HANDLER_TYPE_MISMATCH, id, d, detail);
        }
        if (is_throws) {
            bool hopt = false, ropt = false;
            (void)strip_opt(hp, &hopt);
            (void)strip_opt(rt, &ropt);
            if (!hopt && ropt) {
                char hb[96], rb[96];
                format_ast_type(hp, hb, sizeof(hb));
                format_ast_type(rt, rb, sizeof(rb));
                snprintf(detail, sizeof(detail), "sel=%s part[%u]: handler=%s async_ret=%s",
                         f->selector, i, hb, rb);
                report(v, ISS_ASYNC_HANDLER_RESULT_OPT, id, d, detail);
            }
        }
    }
}

/* Check an ObjC method declaration */
static void check_objc_method(Verify *v, SdkDeclId id, const SdkDecl *d, const SdkForeign *f) {
    v->total_methods++;
    char detail[384];
    const AstDecl *ast = sdk_ast(v->img, id);
    if (!ast || (ast->kind != DECL_FUNC && ast->kind != DECL_INIT)) return;

    bool is_async = (d->mods & MOD_ASYNC) != 0;
    bool is_throws = (d->mods & MOD_THROWS) != 0;
    bool unprototyped = (f->flags & SDK_FOREIGN_UNPROTOTYPED_CALL) != 0;
    if (is_async) v->total_async++;
    if (is_throws && !is_async) v->total_throws++;

    if (!f->encoding || !*f->encoding) {
        snprintf(detail, sizeof(detail), "sel=%s", f->selector ? f->selector : "");
        report(v, ISS_ENC_MISSING, id, d, detail);
        return;
    }

    EncMethod em = parse_objc_encoding(f->encoding);
    if (!em.ok) {
        if (looks_like_clang_simd_encoding(f->encoding)) {
            report(v, ISS_ENC_SIMD_OMITTED, id, d, f->encoding);
            return;
        }
        snprintf(detail, sizeof(detail), "sel=%s enc=%s", f->selector ? f->selector : "", f->encoding);
        report(v, ISS_ENC_PARSE_FAIL, id, d, detail);
        return;
    }

    uint32_t colons = count_colons(f->selector);
    if (!unprototyped && (em.simd_fused || (colons != em.arg_count && looks_like_clang_simd_encoding(f->encoding)))) {
        report(v, ISS_ENC_SIMD_OMITTED, id, d, f->encoding);
        return;
    }
    if (!unprototyped && colons != em.arg_count) {
        snprintf(detail, sizeof(detail), "sel=%s colons=%u enc_args=%u", f->selector, colons, em.arg_count);
        report(v, ISS_ENC_SEL_ARITY, id, d, detail);
    }

    bool has_err_flag = (f->flags & SDK_FOREIGN_ERROR_PARAM) != 0;
    bool has_hdl_flag = (f->flags & SDK_FOREIGN_ASYNC_OF_HANDLER) != 0;
    uint32_t err_at = has_err_flag ? f->error_param : UINT32_MAX;
    uint32_t hdl_at = has_hdl_flag ? f->handler_param : UINT32_MAX;

    if (is_async && !has_hdl_flag) {
        snprintf(detail, sizeof(detail), "sel=%s flags=0x%x", f->selector, f->flags);
        report(v, ISS_MISSING_HANDLER_FLAG, id, d, detail);
    }
    if (is_throws && !is_async && !has_err_flag) {
        snprintf(detail, sizeof(detail), "sel=%s flags=0x%x", f->selector, f->flags);
        report(v, ISS_MISSING_ERROR_FLAG, id, d, detail);
    }

    if (has_err_flag && (err_at == UINT32_MAX || err_at >= em.arg_count)) {
        snprintf(detail, sizeof(detail), "sel=%s error_param=%u enc_args=%u", f->selector, err_at, em.arg_count);
        report(v, ISS_BAD_ERROR_INDEX, id, d, detail);
    } else if (has_err_flag) {
        if (!em.args[err_at].is_ptr_obj && em.args[err_at].code != '^') {
            snprintf(detail, sizeof(detail), "sel=%s error_param=%u enc=%.16s",
                     f->selector, err_at, em.args[err_at].start);
            report(v, ISS_ERROR_PARAM_NOT_PTR_OBJ, id, d, detail);
        }
        if (err_at + 1 != em.arg_count) {
            snprintf(detail, sizeof(detail), "sel=%s error_param=%u of %u", f->selector, err_at, em.arg_count);
            report(v, ISS_ERROR_PARAM_INNER, id, d, detail);
        }
    }

    if (has_hdl_flag && (hdl_at == UINT32_MAX || hdl_at >= em.arg_count)) {
        snprintf(detail, sizeof(detail), "sel=%s handler_param=%u enc_args=%u", f->selector, hdl_at, em.arg_count);
        report(v, ISS_BAD_HANDLER_INDEX, id, d, detail);
    } else if (has_hdl_flag) {
        if (!em.args[hdl_at].is_block) {
            snprintf(detail, sizeof(detail), "sel=%s handler_param=%u enc=%.16s",
                     f->selector, hdl_at, em.args[hdl_at].start);
            report(v, ISS_HANDLER_NOT_BLOCK, id, d, detail);
        }
        if (hdl_at + 1 != em.arg_count) {
            snprintf(detail, sizeof(detail), "sel=%s handler_param=%u of %u", f->selector, hdl_at, em.arg_count);
            report(v, ISS_HANDLER_INNER, id, d, detail);
        }
    }

    uint32_t dropped = (has_err_flag && err_at != UINT32_MAX ? 1u : 0u) +
                       (has_hdl_flag && hdl_at != UINT32_MAX && hdl_at != err_at ? 1u : 0u);
    uint32_t swift_pcount = ast->as.func_decl.param_count;
    bool allow_extra_void = false;
    /* Some methods keep `error: ()` empty-tuple marker for selector disambiguation */
    if (swift_pcount == em.arg_count && has_err_flag) {
        for (uint32_t i = 0; i < swift_pcount; i++) {
            const AstType *pt = unwrap_attr(ast->as.func_decl.params[i].type);
            if (pt && pt->kind == TYPE_TUPLE && pt->as.tuple.elem_count == 0) { allow_extra_void = true; break; }
        }
    }
    /* Some swift_name methods add a leading `_: ()` empty tuple */
    bool leading_empty = (swift_pcount == em.arg_count - dropped + 1 && swift_pcount > 0 &&
                          is_void_ast(ast->as.func_decl.params[0].type));

    if (!unprototyped && !allow_extra_void && !leading_empty &&
        swift_pcount + dropped != em.arg_count && !em.overflow) {
        snprintf(detail, sizeof(detail), "sel=%s swift_params=%u dropped=%u enc_args=%u enc=%s",
                 f->selector, swift_pcount, dropped, em.arg_count, f->encoding);
        report(v, ISS_PARAM_COUNT_MISMATCH, id, d, detail);
    } else if (!unprototyped && !allow_extra_void && !leading_empty && !em.overflow) {
        /* Check each mapped parameter encoding vs Swift type */
        uint32_t si = 0;
        for (uint32_t ei = 0; ei < em.arg_count && si < swift_pcount; ei++) {
            if ((has_err_flag && ei == err_at) || (has_hdl_flag && ei == hdl_at)) continue;
            char where[32];
            snprintf(where, sizeof(where), "param[%u]", si);
            check_enc_vs_ast(v, id, d, &em.args[ei], ast->as.func_decl.params[si].type, where);
            si++;
        }
    }

    /* Check async methods */
    if (is_async && has_hdl_flag) {
        if (em.ret.code != 'v') {
            snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c c_type=%s",
                     f->selector, em.ret.code, f->c_type ? f->c_type : "");
            report(v, ISS_ASYNC_NONVOID_OBJC_RET, id, d, detail);
        }
        check_async_sibling(v, id, d, f, ast, &em);
    }

    /* Check throwing sync methods (NSError**) */
    if (is_throws && !is_async && has_err_flag) {
        const AstType *ret_ty = (ast->kind == DECL_INIT) ? NULL : ast->as.func_decl.ret_type;
        if (ast->kind == DECL_INIT) {
            if (em.ret.code != '@') {
                snprintf(detail, sizeof(detail), "init sel=%s ret_enc=%c", f->selector, em.ret.code);
                report(v, ISS_ERROR_NONOPT_SCALAR, id, d, detail);
            }
        } else if (is_void_ast(ret_ty)) {
            if (em.ret.code != 'B' && em.ret.code != 'c') {
                snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c c_type=%s (throws -> Void)",
                         f->selector, em.ret.code, f->c_type ? f->c_type : "");
                report(v, ISS_ERROR_VOID_NON_BOOL, id, d, detail);
            }
        } else {
            bool ret_opt = false;
            const AstType *inner = strip_opt(ret_ty, &ret_opt);
            if (!ret_opt) {
                if (em.ret.code == 'B' || em.ret.code == 'c') {
                    if (is_bool_ast(inner)) {
                        snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c c_type=%s (throws -> Bool)",
                                 f->selector, em.ret.code, f->c_type ? f->c_type : "");
                        report(v, ISS_ERROR_BOOL_NON_VOID, id, d, detail);
                    }
                } else if (em.ret.code != '@' && em.ret.code != '#' && em.ret.code != '^' && em.ret.code != '*') {
                    char rbuf[96];
                    format_ast_type(ret_ty, rbuf, sizeof(rbuf));
                    snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c c_type=%s swift_ret=%s",
                             f->selector, em.ret.code, f->c_type ? f->c_type : "", rbuf);
                    report(v, ISS_ERROR_NONOPT_SCALAR, id, d, detail);
                }
            } else {
                if (em.ret.code != '@' && em.ret.code != '#' && em.ret.code != '^' && em.ret.code != '*') {
                    char rbuf[96];
                    format_ast_type(ret_ty, rbuf, sizeof(rbuf));
                    snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c c_type=%s swift_ret=%s",
                             f->selector, em.ret.code, f->c_type ? f->c_type : "", rbuf);
                    report(v, ISS_ERROR_OPT_NON_OBJ_PTR, id, d, detail);
                }
            }
        }
    }

    /* Check non-throwing, non-async return encoding */
    if (!is_async && !is_throws && ast->kind == DECL_FUNC) {
        const AstType *ret_ty = ast->as.func_decl.ret_type;
        if (em.ret.code == 'v' && !is_void_ast(ret_ty)) {
            char rbuf[96];
            format_ast_type(ret_ty, rbuf, sizeof(rbuf));
            snprintf(detail, sizeof(detail), "ret: enc=v swift=%s", rbuf);
            report(v, ISS_TYPE_PTR_VS_SCALAR, id, d, detail);
        } else if (em.ret.code != 'v' && ret_ty) {
            check_enc_vs_ast(v, id, d, &em.ret, ret_ty, "ret");
        }
    }

    /* Check inner pointer tracking */
    if ((em.ret.code == '^' || em.ret.code == '*') && !(f->flags & SDK_FOREIGN_POINTER_SEEN)) {
        snprintf(detail, sizeof(detail), "sel=%s ret_enc=%c", f->selector, em.ret.code);
        report(v, ISS_PTR_UNSEEN_INNER, id, d, detail);
    }

    /* Check retained ownership vs selector family */
    if (ast->kind == DECL_FUNC && !(f->flags & SDK_FOREIGN_FACTORY) &&
        (em.ret.code == '@' || em.ret.code == '#')) {
        bool fam_ret = selector_is_retained_family(f->selector);
        bool flag_ret = (f->flags & SDK_FOREIGN_RETAINED) != 0;
        if (fam_ret != flag_ret) {
            snprintf(detail, sizeof(detail), "sel=%s fam_ret=%d flag_ret=%d",
                     f->selector, fam_ret, flag_ret);
            report(v, ISS_RETAIN_OWNERSHIP_ODD, id, d, detail);
        }
    }
}

/* Check an ObjC property declaration */
static void check_objc_property(Verify *v, SdkDeclId id, const SdkDecl *d, const SdkForeign *f) {
    v->total_props++;
    if (!f->encoding || !*f->encoding) {
        report(v, ISS_PROP_ENC_MISSING, id, d, f->selector ? f->selector : "");
        return;
    }
    EncMethod em = parse_objc_encoding(f->encoding);
    if (!em.ok) return;
    if ((em.ret.code == '^' || em.ret.code == '*') && !(f->flags & SDK_FOREIGN_POINTER_SEEN)) {
        report(v, ISS_PTR_UNSEEN_INNER, id, d, f->selector ? f->selector : "");
    }
    const AstDecl *ast = sdk_ast(v->img, id);
    if (!ast || (ast->kind != DECL_VAR && ast->kind != DECL_LET)) return;
    if (!ast->as.var_decl.binding_count) return;
    const AstType *ty = ast->as.var_decl.bindings[0].type;
    if (ty) check_enc_vs_ast(v, id, d, &em.ret, ty, "prop");
}

/* Count parameters in a canonical C function type string like "int (void *, const char *)" */
static int count_c_params(const char *c_type, bool *variadic_out) {
    if (variadic_out) *variadic_out = false;
    if (!c_type || !*c_type) return -1;
    const char *p = c_type;
    /* Skip any leading __attribute__((...)) blocks (e.g. __vector_size__) before the function parameter list. */
    while (*p) {
        const char *attr = strstr(p, "__attribute__");
        const char *lp = strchr(p, '(');
        if (!lp) return -1;
        if (attr && attr < lp) {
            p = lp;
            int d = 0;
            do {
                if (*p == '(') d++;
                else if (*p == ')') d--;
                p++;
            } while (*p && d > 0);
            continue;
        }
        p = lp;
        break;
    }
    while (p && (p[1] == '*' || p[1] == '^')) p = strchr(p + 1, '(');
    if (!p) return -1;
    p++;
    while (*p == ' ') p++;
    if (*p == ')') return 0;
    if (strncmp(p, "void)", 5) == 0) return 0;
    int count = 1, depth = 0;
    for (; *p && (depth || *p != ')'); p++) {
        if (*p == '(' || *p == '[' || *p == '<') depth++;
        else if ((*p == ')' || *p == ']' || *p == '>') && depth > 0) depth--;
        else if (*p == ',' && depth == 0) count++;
        else if (*p == '.' && p[1] == '.' && p[2] == '.' && depth == 0 && variadic_out) *variadic_out = true;
    }
    return count;
}

static void check_c_function(Verify *v, SdkDeclId id, const SdkDecl *d, const SdkForeign *f) {
    v->total_cfuncs++;
    char detail[256];
    if (f->flags & SDK_FOREIGN_ERROR_PARAM) {
        snprintf(detail, sizeof(detail), "c_name=%s error_param=%u", f->c_name ? f->c_name : "", f->error_param);
        report(v, ISS_CFUNC_ERROR_FLAG, id, d, detail);
    }
    if (f->flags & SDK_FOREIGN_ASYNC_OF_HANDLER) {
        snprintf(detail, sizeof(detail), "c_name=%s handler_param=%u", f->c_name ? f->c_name : "", f->handler_param);
        report(v, ISS_CFUNC_ASYNC_FLAG, id, d, detail);
    }
    const AstDecl *ast = sdk_ast(v->img, id);
    if (!ast || (ast->kind != DECL_FUNC && ast->kind != DECL_INIT)) return;
    bool variadic = false;
    int c_count = count_c_params(f->c_type, &variadic);
    if (c_count < 0 || variadic || (f->flags & SDK_FOREIGN_UNPROTOTYPED_CALL)) return;
    uint32_t swift_pcount = ast->as.func_decl.param_count;
    bool has_self = (f->flags & SDK_FOREIGN_SELF_PARAM) != 0;
    if (has_self && f->offset != UINT32_MAX && f->offset >= (uint32_t)c_count) {
        snprintf(detail, sizeof(detail), "c_name=%s self_offset=%u c_params=%d", f->c_name, f->offset, c_count);
        report(v, ISS_CFUNC_SELF_OOB, id, d, detail);
    }
    uint32_t expected = swift_pcount + (has_self && f->offset != UINT32_MAX ? 1u : 0u);
    if (expected != (uint32_t)c_count && !(f->flags & (SDK_FOREIGN_ERROR_PARAM | SDK_FOREIGN_ASYNC_OF_HANDLER))) {
        snprintf(detail, sizeof(detail), "c_name=%s swift=%u self=%d c_params=%d c_type=%s",
                 f->c_name ? f->c_name : "", swift_pcount, has_self && f->offset != UINT32_MAX, c_count,
                 f->c_type ? f->c_type : "");
        report(v, ISS_CFUNC_ARITY_MISMATCH, id, d, detail);
    }
}

static int find_category(const char *name) {
    for (int i = 0; i < ISS_COUNT; i++) {
        if (strcmp(issue_meta[i].name, name) == 0) return i;
    }
    return -1;
}

int main(int argc, char **argv) {
    const char *img_path = NULL;
    Verify v = { .max_examples = 10, .only_category = -1 };
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--max-examples") == 0 && i + 1 < argc) {
            v.max_examples = (uint32_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--category") == 0 && i + 1 < argc) {
            v.only_category = find_category(argv[++i]);
            if (v.only_category < 0) {
                fprintf(stderr, "verify_sdk_abi: unknown category '%s'\n", argv[i]);
                return 2;
            }
        } else if (strcmp(argv[i], "--all") == 0) {
            v.show_all = true;
        } else if (strcmp(argv[i], "--json-summary") == 0) {
            v.json_summary = true;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: %s <sdk.img> [--max-examples N] [--category NAME] [--all] [--json-summary]\n", argv[0]);
            return 2;
        } else {
            img_path = argv[i];
        }
    }
    if (!img_path) {
        fprintf(stderr, "usage: %s <sdk.img> [--max-examples N] [--category NAME] [--all] [--json-summary]\n", argv[0]);
        return 2;
    }

    char err[256] = "";
    v.img = sdk_image_open(img_path, err, sizeof(err));
    if (!v.img) {
        fprintf(stderr, "verify_sdk_abi: %s\n", err);
        return 2;
    }

    uint32_t total = sdk_decl_count(v.img);
    for (SdkDeclId id = 1; id <= total; id++) {
        SdkDecl d;
        if (!sdk_decl(v.img, id, &d)) continue;
        if (!(d.flags & SDK_DECL_FROM_CLANG)) continue;
        v.total_clang++;
        SdkForeign f;
        if (!sdk_foreign(v.img, id, &f)) continue;
        switch (f.kind) {
        case SDK_FOREIGN_OBJC_METHOD: check_objc_method(&v, id, &d, &f); break;
        case SDK_FOREIGN_OBJC_PROPERTY: check_objc_property(&v, id, &d, &f); break;
        case SDK_FOREIGN_FUNCTION: check_c_function(&v, id, &d, &f); break;
        default: break;
        }
    }

    uint32_t silent_total = 0, refused_total = 0;
    for (int i = 0; i < ISS_COUNT; i++) {
        if (issue_meta[i].sev == SEV_SILENT) silent_total += v.counts[i];
        else if (issue_meta[i].sev == SEV_REFUSED) refused_total += v.counts[i];
    }

    if (v.json_summary) {
        printf("{\"image\":\"%s\",\"target\":\"%s\",\"sdk_build\":\"%s\",\"clang_decls\":%u,"
               "\"objc_methods\":%u,\"async_methods\":%u,\"throws_methods\":%u,\"objc_props\":%u,"
               "\"c_funcs\":%u,\"silent_mismatches\":%u,\"refused\":%u,\"counts\":{",
               img_path, sdk_image_target(v.img), sdk_image_sdk_build(v.img),
               v.total_clang, v.total_methods, v.total_async, v.total_throws,
               v.total_props, v.total_cfuncs, silent_total, refused_total);
        bool first = true;
        for (int i = 0; i < ISS_COUNT; i++) {
            if (!v.counts[i]) continue;
            printf("%s\"%s\":%u", first ? "" : ",", issue_meta[i].name, v.counts[i]);
            first = false;
        }
        printf("}}\n");
    } else {
        printf("\n=== verify_sdk_abi summary: %s (%s, build %s) ===\n",
               img_path, sdk_image_target(v.img), sdk_image_sdk_build(v.img));
        printf("modules=%u decls=%u from_clang=%u objc_methods=%u (async=%u throws=%u) props=%u cfuncs=%u\n\n",
               sdk_module_count(v.img), total, v.total_clang, v.total_methods,
               v.total_async, v.total_throws, v.total_props, v.total_cfuncs);
        for (int i = 0; i < ISS_COUNT; i++) {
            if (!v.counts[i]) continue;
            const char *tag = issue_meta[i].sev == SEV_SILENT ? "SILENT " :
                              issue_meta[i].sev == SEV_REFUSED ? "REFUSED" : "INFO   ";
            printf("  %s  %-28s %6u   %s\n", tag, issue_meta[i].name, v.counts[i], issue_meta[i].desc);
        }
        printf("\nsilent_mismatches=%u refused=%u\n", silent_total, refused_total);
    }

    sdk_image_close(v.img);
    if (fflush(stdout) != 0) return 2;
    return silent_total ? 1 : 0;
}

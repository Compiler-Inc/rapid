#ifndef SWIFT_MANGLE_H
#define SWIFT_MANGLE_H
#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char words[64][64];
    int count;
} SmWordTable;

static inline void sm_init(SmWordTable *wt) { wt->count = 0; }

typedef struct {
    size_t start, len;
    bool is_word;
    char text[64];
    int sub_idx;
} SmPiece;

static inline int sm_find_word(const SmWordTable *wt, const char *w, size_t len) {
    for (int i = 0; i < wt->count && i < 26; i++) {
        if (strlen(wt->words[i]) == len && memcmp(wt->words[i], w, len) == 0)
            return i;
    }
    return -1;
}

static inline void sm_add_word(SmWordTable *wt, const char *w, size_t len) {
    if (wt->count >= 26 || len < 2 || len >= 63) return;
    if (sm_find_word(wt, w, len) >= 0) return;
    memcpy(wt->words[wt->count], w, len);
    wt->words[wt->count][len] = '\0';
    wt->count++;
}

/*
 * Exact Swift 6.4.4 identifier word splitting (matching swift::Mangle::mangleIdentifier):
 *   - Non-alpha chars cannot start a word (grouped as separator pieces).
 *   - A word starts at an alpha char and continues through alnum chars, splitting
 *     only on an uppercase letter that follows a non-uppercase char (lower or digit).
 *   - Thus:
 *       "B04"         -> ["B04"]
 *       "T7"          -> ["T7"]
 *       "URLBox"      -> ["URLBox"]
 *       "xURL"        -> ["x", "URL"]
 *       "UserProfile" -> ["User", "Profile"]
 *       "userId"      -> ["user", "Id"]
 *       "my2ndItem"   -> ["my2nd", "Item"]
 *       "a_b"         -> ["a", "_", "b"]
 *   - Word substitution casing: lowercase ('a'+idx) for every non-final substitution
 *     in the identifier, uppercase ('A'+idx) for the final substitution.
 *     A trailing '0' terminates the identifier only when the final piece is a substitution.
 */
static inline int sm_split_ident(const char *ident, SmPiece *out, int max_out) {
    size_t n = strlen(ident), i = 0;
    int np = 0;
    while (i < n && np < max_out) {
        SmPiece *p = &out[np];
        p->start = i; p->sub_idx = -1; p->is_word = false; p->text[0] = 0;
        if (!isalpha((unsigned char)ident[i])) {
            while (i < n && !isalpha((unsigned char)ident[i])) i++;
            p->len = i - p->start;
            np++;
            continue;
        }
        size_t ws = i++;
        while (i < n) {
            unsigned char prev = (unsigned char)ident[i - 1];
            unsigned char cur = (unsigned char)ident[i];
            if (!isalnum(cur)) break;
            if (isupper(cur) && !isupper(prev)) break;
            i++;
        }
        p->len = i - ws;
        if (p->len >= 2 && p->len < 63) {
            p->is_word = true;
            memcpy(p->text, ident + ws, p->len);
            p->text[p->len] = '\0';
        }
        np++;
    }
    return np;
}

static inline bool sm_append_ident(char *buf, size_t cap, size_t *pos, SmWordTable *wt, const char *ident) {
    SmPiece pieces[64];
    int np = sm_split_ident(ident, pieces, 64);
    bool any_sub = false;
    SmWordTable cur = *wt;
    for (int i = 0; i < np; i++) {
        if (!pieces[i].is_word) continue;
        int idx = sm_find_word(&cur, pieces[i].text, pieces[i].len);
        if (idx >= 0) {
            pieces[i].sub_idx = idx;
            any_sub = true;
        } else {
            sm_add_word(&cur, pieces[i].text, pieces[i].len);
        }
    }
    *wt = cur;
    if (!any_sub) {
        int w = snprintf(buf + *pos, cap - *pos, "%zu%s", strlen(ident), ident);
        if (w < 0 || *pos + (size_t)w >= cap) return false;
        *pos += (size_t)w;
        return true;
    }
    if (*pos + 2 >= cap) return false;
    buf[(*pos)++] = '0';
    bool last_was_sub = false;
    for (int i = 0; i < np; i++) {
        if (pieces[i].sub_idx >= 0) {
            bool has_later_sub = false;
            for (int j = i + 1; j < np; j++) {
                if (pieces[j].sub_idx >= 0) { has_later_sub = true; break; }
            }
            char ch = (char)((has_later_sub ? 'a' : 'A') + pieces[i].sub_idx);
            if (*pos + 2 >= cap) return false;
            buf[(*pos)++] = ch;
            last_was_sub = true;
        } else {
            size_t st = pieces[i].start, en = st + pieces[i].len;
            while (i + 1 < np && pieces[i + 1].sub_idx < 0) { i++; en = pieces[i].start + pieces[i].len; }
            int w = snprintf(buf + *pos, cap - *pos, "%zu%.*s", en - st, (int)(en - st), ident + st);
            if (w < 0 || *pos + (size_t)w >= cap) return false;
            *pos += (size_t)w;
            last_was_sub = false;
        }
    }
    if (last_was_sub) { if (*pos + 2 >= cap) return false; buf[(*pos)++] = '0'; }
    buf[*pos] = '\0';
    return true;
}

/* ============================================================================
 * Swift 6.4.4 Complete Mangling Engine (backwards-compatible additions)
 *
 * Covers:
 *   - S<n><std> run-length collapsing (e.g. S2i, S17i, S2S, S2d, S2b, S2u, S2f)
 *   - Exact A..Z / coalesced AaB / A_ / A0_ / A<n-1>_ type substitution table
 *   - Nested nominal types, generic specializations, extensions (E)
 *   - Opaque return types (Qr / QOMQ), existentials (_p / composition)
 *   - Attributed closures (@escaping, @noescape, @Sendable, @MainActor,
 *     async, throws, typed throws, inout)
 *   - Labeled and unlabeled tuples (_t)
 *   - Fixed-width integers (Int8..64, UInt, UInt8..64), Float, Unicode.Scalar,
 *     StaticString, Unsafe*Pointer / Unsafe*BufferPointer
 *   - All accessor kinds: vg, vs, vM, vr, vpMV, vpWvd, vpfi, vau, vgZ, vsZ,
 *     vMZ, vpZ, vpZMV, Wz, WZ, cfC, fC, fc, fd, fD, Tu, QOMQ
 * ============================================================================ */

#define SM_TSUB_MAX     64
#define SM_TSUB_KEY_CAP 128

typedef struct {
    char keys[SM_TSUB_MAX][SM_TSUB_KEY_CAP];
    int count;
    size_t last_sub_end;
    size_t last_sub_start;
    int last_sub_idx;
    int last_sub_run;
    bool last_was_letter;
} SmTypeSubTable;

typedef struct {
    char prev_std;
    int prev_cnt;
    size_t prev_pos;
} SmRunState;

typedef struct {
    char *buf;
    size_t cap;
    size_t pos;
    SmWordTable wt;
    SmTypeSubTable subs;
    SmRunState run;
    const char *cur_mod;
    bool ok;
} SmCtx;

static inline void sm_run_reset(SmRunState *rs) {
    if (!rs) return;
    rs->prev_std = 0;
    rs->prev_cnt = 0;
    rs->prev_pos = 0;
}

static inline void sm_tsub_init(SmTypeSubTable *st) {
    st->count = 0;
    st->last_sub_end = (size_t)-1;
    st->last_sub_start = (size_t)-1;
    st->last_sub_idx = -1;
    st->last_sub_run = 0;
    st->last_was_letter = false;
}

static inline int sm_tsub_find(const SmTypeSubTable *st, const char *key) {
    if (!st || !key || !key[0]) return -1;
    for (int i = 0; i < st->count && i < SM_TSUB_MAX; i++) {
        if (st->keys[i][0] && strcmp(st->keys[i], key) == 0)
            return i;
    }
    return -1;
}

static inline void sm_tsub_add(SmTypeSubTable *st, const char *key) {
    if (!st || !key || !key[0] || st->count >= SM_TSUB_MAX) return;
    if (sm_tsub_find(st, key) >= 0) return;
    snprintf(st->keys[st->count], SM_TSUB_KEY_CAP, "%s", key);
    st->count++;
}

static inline bool sm_raw(char *buf, size_t cap, size_t *pos, const char *s) {
    size_t l = strlen(s);
    if (*pos + l >= cap) return false;
    memcpy(buf + *pos, s, l);
    *pos += l;
    buf[*pos] = '\0';
    return true;
}

static inline bool sm_ch(char *buf, size_t cap, size_t *pos, char c) {
    if (*pos + 1 >= cap) return false;
    buf[(*pos)++] = c;
    buf[*pos] = '\0';
    return true;
}

/* Swift 6.4.4 mangleIndex: 0 -> "_", n >= 1 -> "<n-1>_" */
static inline bool sm_emit_index(char *buf, size_t cap, size_t *pos, int n) {
    if (n <= 0) return sm_ch(buf, cap, pos, '_');
    int w = snprintf(buf + *pos, cap - *pos, "%d_", n - 1);
    if (w < 0 || *pos + (size_t)w >= cap) return false;
    *pos += (size_t)w;
    return true;
}

/*
 * Emit a substitution reference matching Swift 6.4.4 appendSubstitution:
 *   - idx 0..25:  "A<A+idx>" (or coalesced "<prev_lower><A+idx>" if immediately
 *                 after a single-letter substitution; identical consecutive
 *                 letters compress to "A<count><A+idx>", e.g. AA+AA+AD -> A2aD).
 *   - idx >= 26:  "A" + mangleIndex(idx - 26) (i.e. 26->"A_", 27->"A0_",
 *                 29->"A2_", ...), never coalesced.
 */
static inline bool sm_tsub_emit(char *buf, size_t cap, size_t *pos,
                                SmTypeSubTable *st, int idx) {
    if (idx < 0) return false;
    if (idx < 26) {
        if (st->last_was_letter && st->last_sub_end == *pos && *pos >= 2) {
            if (idx == st->last_sub_idx && st->last_sub_start < *pos) {
                /* Repeat run of identical single-letter substitution: A2A, A3A, ... */
                int new_run = st->last_sub_run + 1;
                char tmp[24];
                int n = snprintf(tmp, sizeof(tmp), "%d%c", new_run, (char)('A' + idx));
                if (n < 0 || st->last_sub_start + (size_t)n >= cap) return false;
                memcpy(buf + st->last_sub_start, tmp, (size_t)n);
                *pos = st->last_sub_start + (size_t)n;
                buf[*pos] = '\0';
                st->last_sub_end = *pos;
                st->last_sub_run = new_run;
                st->last_was_letter = true;
                return true;
            }
            char prev = buf[*pos - 1];
            if (prev >= 'A' && prev <= 'Z') {
                buf[*pos - 1] = (char)(prev - 'A' + 'a');
                st->last_sub_start = *pos;
                if (!sm_ch(buf, cap, pos, (char)('A' + idx))) return false;
                st->last_sub_end = *pos;
                st->last_sub_idx = idx;
                st->last_sub_run = 1;
                st->last_was_letter = true;
                return true;
            }
        }
        if (!sm_ch(buf, cap, pos, 'A')) return false;
        st->last_sub_start = *pos;
        if (!sm_ch(buf, cap, pos, (char)('A' + idx))) return false;
        st->last_sub_end = *pos;
        st->last_sub_idx = idx;
        st->last_sub_run = 1;
        st->last_was_letter = true;
        return true;
    }
    if (!sm_ch(buf, cap, pos, 'A')) return false;
    if (!sm_emit_index(buf, cap, pos, idx - 26)) return false;
    st->last_sub_end = *pos;
    st->last_sub_start = (size_t)-1;
    st->last_sub_idx = -1;
    st->last_sub_run = 0;
    st->last_was_letter = false;
    return true;
}

/* Emit a standard library shorthand type with S<n><ch> run-length collapsing. */
static inline bool sm_emit_std_type(char *buf, size_t cap, size_t *pos,
                                    SmRunState *rs, char std_ch) {
    if (rs && rs->prev_std == std_ch) {
        rs->prev_cnt++;
        *pos = rs->prev_pos;
        char tmp[24];
        snprintf(tmp, sizeof(tmp), "S%d%c", rs->prev_cnt, std_ch);
        return sm_raw(buf, cap, pos, tmp);
    }
    if (rs) {
        rs->prev_std = std_ch;
        rs->prev_cnt = 1;
        rs->prev_pos = *pos;
    }
    char tmp[3] = { 'S', std_ch, '\0' };
    return sm_raw(buf, cap, pos, tmp);
}

static inline void sm_ctx_init(SmCtx *c, char *buf, size_t cap, const char *cur_mod) {
    c->buf = buf;
    c->cap = cap;
    c->pos = 0;
    c->cur_mod = cur_mod;
    c->ok = (buf != NULL && cap > 0);
    if (c->ok) buf[0] = '\0';
    sm_init(&c->wt);
    sm_tsub_init(&c->subs);
    sm_run_reset(&c->run);
}

static inline bool sm_ctx_raw(SmCtx *c, const char *s) {
    if (!c->ok) return false;
    sm_run_reset(&c->run);
    c->ok = sm_raw(c->buf, c->cap, &c->pos, s);
    return c->ok;
}

static inline bool sm_ctx_ch(SmCtx *c, char ch) {
    if (!c->ok) return false;
    sm_run_reset(&c->run);
    c->ok = sm_ch(c->buf, c->cap, &c->pos, ch);
    return c->ok;
}

static inline bool sm_ctx_ident(SmCtx *c, const char *ident) {
    if (!c->ok) return false;
    sm_run_reset(&c->run);
    c->ok = sm_append_ident(c->buf, c->cap, &c->pos, &c->wt, ident);
    return c->ok;
}

static inline bool sm_ctx_std(SmCtx *c, char std_ch) {
    if (!c->ok) return false;
    c->ok = sm_emit_std_type(c->buf, c->cap, &c->pos, &c->run, std_ch);
    return c->ok;
}

static inline bool sm_ctx_sub(SmCtx *c, int idx) {
    if (!c->ok) return false;
    sm_run_reset(&c->run);
    c->ok = sm_tsub_emit(c->buf, c->cap, &c->pos, &c->subs, idx);
    return c->ok;
}

static inline const char *sm_std_module_abbrev(const char *mod) {
    if (!mod) return NULL;
    if (strcmp(mod, "Swift") == 0)        return "s";
    if (strcmp(mod, "_Concurrency") == 0) return "Sc";
    if (strcmp(mod, "ObjectiveC") == 0)   return "So";
    if (strcmp(mod, "__C") == 0)          return "So";
    return NULL;
}

/* Mangle a module prefix, registering it as a substitution slot when non-stdlib. */
static inline bool sm_ctx_module(SmCtx *c, const char *mod) {
    if (!c->ok || !mod || !mod[0]) return false;
    const char *abbr = sm_std_module_abbrev(mod);
    if (abbr) return sm_ctx_raw(c, abbr);
    char key[SM_TSUB_KEY_CAP];
    snprintf(key, sizeof(key), "M:%s", mod);
    int idx = sm_tsub_find(&c->subs, key);
    if (idx >= 0) return sm_ctx_sub(c, idx);
    if (!sm_ctx_ident(c, mod)) return false;
    sm_tsub_add(&c->subs, key);
    return true;
}

static inline const char *sm_fixed_int_code(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "Int8") == 0)           return "s4Int8V";
    if (strcmp(name, "Int16") == 0)          return "s5Int16V";
    if (strcmp(name, "Int32") == 0)          return "s5Int32V";
    if (strcmp(name, "Int64") == 0)          return "s5Int64V";
    if (strcmp(name, "UInt") == 0)           return "Su";
    if (strcmp(name, "UInt8") == 0)          return "s5UInt8V";
    if (strcmp(name, "UInt16") == 0)         return "s6UInt16V";
    if (strcmp(name, "UInt32") == 0)         return "s6UInt32V";
    if (strcmp(name, "UInt64") == 0)         return "s6UInt64V";
    if (strcmp(name, "Unicode.Scalar") == 0) return "s7UnicodeO6ScalarV";
    if (strcmp(name, "StaticString") == 0)   return "s12StaticStringV";
    if (strcmp(name, "CGFloat") == 0)        return "12CoreGraphics7CGFloatV";
    if (strcmp(name, "Never") == 0)          return "s5NeverO";
    if (strcmp(name, "Error") == 0)          return "s5ErrorP";
    if (strcmp(name, "MainActor") == 0)      return "ScM";
    return NULL;
}

/* ---- Structured Swift 6.4.4 type representation ---- */

typedef enum {
    SM_TY_VOID = 0,
    SM_TY_INT,
    SM_TY_DOUBLE,
    SM_TY_FLOAT,
    SM_TY_CGFLOAT,
    SM_TY_BOOL,
    SM_TY_STRING,
    SM_TY_UINT,
    SM_TY_INT8,
    SM_TY_INT16,
    SM_TY_INT32,
    SM_TY_INT64,
    SM_TY_UINT8,
    SM_TY_UINT16,
    SM_TY_UINT32,
    SM_TY_UINT64,
    SM_TY_UNICODE_SCALAR,
    SM_TY_STATIC_STRING,
    SM_TY_ANY,
    SM_TY_ANYOBJECT,
    SM_TY_NEVER,
    SM_TY_NOMINAL,       /* module + path[0..npath-1] + optional generic_args */
    SM_TY_OPTIONAL,      /* inner */
    SM_TY_ARRAY,         /* inner */
    SM_TY_DICT,          /* inner (key), val (value) */
    SM_TY_SET,           /* inner */
    SM_TY_RESULT,        /* inner (ok), val (err) */
    SM_TY_PTR,           /* UnsafePointer<inner> */
    SM_TY_MUT_PTR,       /* UnsafeMutablePointer<inner> */
    SM_TY_RAW_PTR,       /* UnsafeRawPointer */
    SM_TY_MUT_RAW_PTR,   /* UnsafeMutableRawPointer */
    SM_TY_BUF_PTR,       /* UnsafeBufferPointer<inner> */
    SM_TY_MUT_BUF_PTR,   /* UnsafeMutableBufferPointer<inner> */
    SM_TY_RAW_BUF_PTR,   /* UnsafeRawBufferPointer */
    SM_TY_MUT_RAW_BUF_PTR,/* UnsafeMutableRawBufferPointer */
    SM_TY_EXISTENTIAL,   /* protos[0..nprotos-1] */
    SM_TY_OPAQUE,        /* Qr */
    SM_TY_TUPLE,         /* elems[0..nelems-1] with optional labels */
    SM_TY_CLOSURE,       /* params + ret + attrs */
    SM_TY_GENERIC_PARAM, /* gp_depth, gp_index */
    SM_TY_INOUT,         /* inner */
    SM_TY_METATYPE,      /* inner */
    SM_TY_DEP_MEMBER,    /* dep_base.dep_name (e.g. T.Canvas -> 6CanvasQz) */
    SM_TY_PACK_PARAM,    /* generic parameter pack (each T) */
    SM_TY_PACK_EXPANSION,/* pack expansion (repeat <inner> over <val>) */
    SM_TY_SHARED,        /* __shared <inner> -> h */
    SM_TY_OWNED,         /* __owned / consuming / sending <inner> -> n */
    SM_TY_BORROWING,     /* borrowing <inner> */
    SM_TY_SENDING,       /* sending <inner> -> n (param) / Yu (closure param) */
} SmTypeKind;

typedef enum {
    SM_OWN_DEFAULT = 0,
    SM_OWN_INOUT,        /* z */
    SM_OWN_SHARED,       /* h */
    SM_OWN_BORROWING,    /* no suffix on normal Swift 6.4.4 func */
    SM_OWN_CONSUMING,    /* n */
    SM_OWN_OWNED,        /* n */
    SM_OWN_SENDING,      /* n on func, Yu on closure param */
} SmParamOwnership;

typedef enum {
    SM_GEN_REQ_CONFORM = 0,   /* T: P (or default when is_same_type==false) */
    SM_GEN_REQ_SAME_TYPE = 1, /* T == U (or default when is_same_type==true) */
    SM_GEN_REQ_PACK = 2,      /* each T (Rv<idx>) */
    SM_GEN_REQ_SAME_SHAPE = 3,/* same pack shape (<other>Rh<idx>) */
} SmGenReqKind;

typedef struct {
    const char *name;
    char kind_ch; /* 'V' struct, 'O' enum, 'C' class, 'P' protocol */
} SmNominalSeg;

typedef struct SmType SmType;

typedef struct {
    const char *label; /* NULL or "" for unlabeled */
    const SmType *type;
} SmTupleElem;

struct SmType {
    SmTypeKind kind;
    const char *module;
    const SmNominalSeg *path;
    int npath;
    const SmType *const *gen_args;
    int ngen_args;
    const SmType *inner;
    const SmType *val;
    const SmType *const *protos;
    int nprotos;
    const SmTupleElem *tuple_elems;
    int ntuple_elems;
    /* Closure fields */
    const SmType *const *fn_params;
    int nfn_params;
    const SmType *fn_ret;
    bool fn_escaping;
    bool fn_sendable;
    bool fn_main_actor;
    bool fn_async;
    bool fn_throws;
    const SmType *fn_error_ty; /* non-NULL => typed throws */
    /* Generic parameter */
    int gp_depth;
    int gp_index;
    /* Dependent member (associated type) & nested generic arg list */
    const SmType *dep_base;
    const char *dep_name;
    bool gen_empty_outer;
    const SmType *const *gen_outer_args;
    int ngen_outer_args;
    /* Wave-28F extensions (zero-default = unchanged Wave-24D behavior) */
    const char *const *dep_path; /* multi-segment assoc path, e.g. {"Sub","Item"} */
    int ndep_path;
    bool fn_sending_ret;         /* closure returning `sending R` -> YT */
    const SmParamOwnership *fn_param_ownerships; /* optional per-param ownership for closure */
    bool is_marker_proto;        /* e.g. Sendable (excluded from existential/req sorting if omitted) */
};

/* Accessor & special symbol kinds */
typedef enum {
    SM_ACC_FUNC = 0,     /* F (or FZ if is_static) */
    SM_ACC_VG,           /* vg */
    SM_ACC_VS,           /* vs */
    SM_ACC_VM,           /* vM */
    SM_ACC_VR,           /* vr */
    SM_ACC_VPMV,         /* vpMV */
    SM_ACC_VPWVD,        /* vpWvd */
    SM_ACC_VPFI,         /* vpfi */
    SM_ACC_VAU,          /* vau */
    SM_ACC_VGZ,          /* vgZ */
    SM_ACC_VSZ,          /* vsZ */
    SM_ACC_VMZ,          /* vMZ */
    SM_ACC_VPZ,          /* vpZ */
    SM_ACC_VPZMV,        /* vpZMV */
    SM_ACC_WZ,           /* Wz (static once token) */
    SM_ACC_WZ_INIT,      /* WZ (static once init) */
    SM_ACC_ALLOC_INIT,   /* cfC */
    SM_ACC_INIT,         /* fC */
    SM_ACC_INIT_IMPL,    /* fc */
    SM_ACC_DEINIT,       /* fd */
    SM_ACC_DEALLOC,      /* fD */
    SM_ACC_ASYNC_TU,     /* Tu (async function pointer tuple suffix) */
    SM_ACC_OPAQUE_DESC,  /* QOMQ (opaque return descriptor suffix) */
    /* Wave-28F extended property & subscript accessors */
    SM_ACC_VP,           /* vp (global variable storage) */
    SM_ACC_WZ_UNDERSCORE,/* _WZ (static once init with Swift 6 underscore) */
    SM_ACC_VM_RESUME,    /* vM.resume.0 */
    SM_ACC_VMZ_RESUME,   /* vMZ.resume.0 */
    SM_ACC_VR_RESUME,    /* vr.resume.0 */
    SM_ACC_IG,           /* ig (subscript getter) */
    SM_ACC_IS,           /* is (subscript setter) */
    SM_ACC_IM,           /* iM (subscript modify) */
    SM_ACC_IR,           /* ir (subscript read) */
    SM_ACC_IPMV,         /* ipMV (subscript keypath descriptor) */
    SM_ACC_IGZ,          /* igZ (static/class subscript getter) */
    SM_ACC_ISZ,          /* isZ (static/class subscript setter) */
    SM_ACC_IMZ,          /* iMZ (static/class subscript modify) */
    SM_ACC_IPZMV,        /* ipZMV (static/class subscript keypath descriptor) */
    SM_ACC_IM_RESUME,    /* iM.resume.0 */
    SM_ACC_IR_RESUME,    /* ir.resume.0 */
} SmAccessorKind;

static inline const char *sm_accessor_suffix(SmAccessorKind k) {
    switch (k) {
    case SM_ACC_FUNC:          return "F";
    case SM_ACC_VG:            return "vg";
    case SM_ACC_VS:            return "vs";
    case SM_ACC_VM:            return "vM";
    case SM_ACC_VR:            return "vr";
    case SM_ACC_VPMV:          return "vpMV";
    case SM_ACC_VPWVD:         return "vpWvd";
    case SM_ACC_VPFI:          return "vpfi";
    case SM_ACC_VAU:           return "vau";
    case SM_ACC_VGZ:           return "vgZ";
    case SM_ACC_VSZ:           return "vsZ";
    case SM_ACC_VMZ:           return "vMZ";
    case SM_ACC_VPZ:           return "vpZ";
    case SM_ACC_VPZMV:         return "vpZMV";
    case SM_ACC_WZ:            return "Wz";
    case SM_ACC_WZ_INIT:       return "WZ";
    case SM_ACC_ALLOC_INIT:    return "cfC";
    case SM_ACC_INIT:          return "fC";
    case SM_ACC_INIT_IMPL:     return "cfc";
    case SM_ACC_DEINIT:        return "fd";
    case SM_ACC_DEALLOC:       return "fD";
    case SM_ACC_ASYNC_TU:      return "Tu";
    case SM_ACC_OPAQUE_DESC:   return "QOMQ";
    case SM_ACC_VP:            return "vp";
    case SM_ACC_WZ_UNDERSCORE: return "_WZ";
    case SM_ACC_VM_RESUME:     return "vM.resume.0";
    case SM_ACC_VMZ_RESUME:    return "vMZ.resume.0";
    case SM_ACC_VR_RESUME:     return "vr.resume.0";
    case SM_ACC_IG:            return "ig";
    case SM_ACC_IS:            return "is";
    case SM_ACC_IM:            return "iM";
    case SM_ACC_IR:            return "ir";
    case SM_ACC_IPMV:          return "ipMV";
    case SM_ACC_IGZ:           return "igZ";
    case SM_ACC_ISZ:           return "isZ";
    case SM_ACC_IMZ:           return "iMZ";
    case SM_ACC_IPZMV:         return "ipZMV";
    case SM_ACC_IM_RESUME:     return "iM.resume.0";
    case SM_ACC_IR_RESUME:     return "ir.resume.0";
    }
    return "F";
}

/* Build canonical key for a type (used for exact substitution matching). */
static inline void sm_type_key(const SmType *t, char *out, size_t cap, size_t *pos) {
    if (!t || *pos + 8 >= cap) return;
    int w = 0;
    switch (t->kind) {
    case SM_TY_VOID:           w = snprintf(out + *pos, cap - *pos, "y"); break;
    case SM_TY_INT:            w = snprintf(out + *pos, cap - *pos, "Si"); break;
    case SM_TY_DOUBLE:         w = snprintf(out + *pos, cap - *pos, "Sd"); break;
    case SM_TY_FLOAT:          w = snprintf(out + *pos, cap - *pos, "Sf"); break;
    case SM_TY_CGFLOAT:        w = snprintf(out + *pos, cap - *pos, "CGF"); break;
    case SM_TY_BOOL:           w = snprintf(out + *pos, cap - *pos, "Sb"); break;
    case SM_TY_STRING:         w = snprintf(out + *pos, cap - *pos, "SS"); break;
    case SM_TY_UINT:           w = snprintf(out + *pos, cap - *pos, "Su"); break;
    case SM_TY_INT8:           w = snprintf(out + *pos, cap - *pos, "i8"); break;
    case SM_TY_INT16:          w = snprintf(out + *pos, cap - *pos, "i16"); break;
    case SM_TY_INT32:          w = snprintf(out + *pos, cap - *pos, "i32"); break;
    case SM_TY_INT64:          w = snprintf(out + *pos, cap - *pos, "i64"); break;
    case SM_TY_UINT8:          w = snprintf(out + *pos, cap - *pos, "u8"); break;
    case SM_TY_UINT16:         w = snprintf(out + *pos, cap - *pos, "u16"); break;
    case SM_TY_UINT32:         w = snprintf(out + *pos, cap - *pos, "u32"); break;
    case SM_TY_UINT64:         w = snprintf(out + *pos, cap - *pos, "u64"); break;
    case SM_TY_UNICODE_SCALAR: w = snprintf(out + *pos, cap - *pos, "US"); break;
    case SM_TY_STATIC_STRING:  w = snprintf(out + *pos, cap - *pos, "StS"); break;
    case SM_TY_ANY:            w = snprintf(out + *pos, cap - *pos, "yp"); break;
    case SM_TY_ANYOBJECT:      w = snprintf(out + *pos, cap - *pos, "yXl"); break;
    case SM_TY_NEVER:          w = snprintf(out + *pos, cap - *pos, "Nv"); break;
    case SM_TY_RAW_PTR:        w = snprintf(out + *pos, cap - *pos, "SV"); break;
    case SM_TY_MUT_RAW_PTR:    w = snprintf(out + *pos, cap - *pos, "Sv"); break;
    case SM_TY_RAW_BUF_PTR:    w = snprintf(out + *pos, cap - *pos, "SW"); break;
    case SM_TY_MUT_RAW_BUF_PTR:w = snprintf(out + *pos, cap - *pos, "Sw"); break;
    case SM_TY_OPAQUE:         w = snprintf(out + *pos, cap - *pos, "Qr"); break;
    case SM_TY_GENERIC_PARAM:
        w = snprintf(out + *pos, cap - *pos, "GP%d_%d", t->gp_depth, t->gp_index);
        break;
    case SM_TY_PACK_PARAM:
        w = snprintf(out + *pos, cap - *pos, "PK%d_%d", t->gp_depth, t->gp_index);
        break;
    case SM_TY_PACK_EXPANSION:
        w = snprintf(out + *pos, cap - *pos, "PE(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
        sm_type_key(t->val, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_DEP_MEMBER:
        w = snprintf(out + *pos, cap - *pos, "DM(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->dep_base, out, cap, pos);
        if (t->dep_path && t->ndep_path > 0) {
            for (int i = 0; i < t->ndep_path; i++) {
                w = snprintf(out + *pos, cap - *pos, ".%s", t->dep_path[i] ? t->dep_path[i] : "");
                if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
            }
            if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        } else {
            w = snprintf(out + *pos, cap - *pos, ".%s)", t->dep_name ? t->dep_name : "");
            if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        }
        return;
    case SM_TY_NOMINAL: {
        w = snprintf(out + *pos, cap - *pos, "N:%s", t->module ? t->module : "");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        for (int i = 0; i < t->npath; i++) {
            w = snprintf(out + *pos, cap - *pos, ".%s:%c",
                         t->path[i].name ? t->path[i].name : "", t->path[i].kind_ch);
            if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        }
        if (t->ngen_args > 0) {
            w = snprintf(out + *pos, cap - *pos, "<");
            if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
            for (int i = 0; i < t->ngen_args; i++) {
                if (i > 0 && *pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
                sm_type_key(t->gen_args[i], out, cap, pos);
            }
            if (*pos + 1 < cap) { out[(*pos)++] = '>'; out[*pos] = '\0'; }
        }
        return;
    }
    case SM_TY_OPTIONAL:
        w = snprintf(out + *pos, cap - *pos, "O(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_ARRAY:
        w = snprintf(out + *pos, cap - *pos, "Ar(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_SET:
        w = snprintf(out + *pos, cap - *pos, "Se(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_DICT:
        w = snprintf(out + *pos, cap - *pos, "Di(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
        sm_type_key(t->val, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_RESULT:
        w = snprintf(out + *pos, cap - *pos, "Re(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
        sm_type_key(t->val, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_PTR:
    case SM_TY_MUT_PTR:
    case SM_TY_BUF_PTR:
    case SM_TY_MUT_BUF_PTR:
    case SM_TY_INOUT:
    case SM_TY_SHARED:
    case SM_TY_OWNED:
    case SM_TY_BORROWING:
    case SM_TY_SENDING:
    case SM_TY_METATYPE:
        w = snprintf(out + *pos, cap - *pos, "W%d(", (int)t->kind);
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        sm_type_key(t->inner, out, cap, pos);
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_EXISTENTIAL:
        w = snprintf(out + *pos, cap - *pos, "Ex(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        for (int i = 0; i < t->nprotos; i++) {
            if (i > 0 && *pos + 1 < cap) { out[(*pos)++] = '&'; out[*pos] = '\0'; }
            sm_type_key(t->protos[i], out, cap, pos);
        }
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_TUPLE:
        w = snprintf(out + *pos, cap - *pos, "Tu(");
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        for (int i = 0; i < t->ntuple_elems; i++) {
            if (i > 0 && *pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
            if (t->tuple_elems[i].label && t->tuple_elems[i].label[0]) {
                w = snprintf(out + *pos, cap - *pos, "%s:", t->tuple_elems[i].label);
                if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
            }
            sm_type_key(t->tuple_elems[i].type, out, cap, pos);
        }
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    case SM_TY_CLOSURE:
        w = snprintf(out + *pos, cap - *pos, "Fn%d%d%d%d%d(",
                     t->fn_escaping ? 1 : 0, t->fn_sendable ? 1 : 0,
                     t->fn_main_actor ? 1 : 0, t->fn_async ? 1 : 0,
                     t->fn_throws ? 1 : 0);
        if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
        for (int i = 0; i < t->nfn_params; i++) {
            if (i > 0 && *pos + 1 < cap) { out[(*pos)++] = ','; out[*pos] = '\0'; }
            sm_type_key(t->fn_params[i], out, cap, pos);
        }
        if (*pos + 2 < cap) { out[(*pos)++] = '-'; out[(*pos)++] = '>'; out[*pos] = '\0'; }
        sm_type_key(t->fn_ret, out, cap, pos);
        if (t->fn_error_ty) {
            if (*pos + 1 < cap) { out[(*pos)++] = '!'; out[*pos] = '\0'; }
            sm_type_key(t->fn_error_ty, out, cap, pos);
        }
        if (*pos + 1 < cap) { out[(*pos)++] = ')'; out[*pos] = '\0'; }
        return;
    }
    if (w > 0 && *pos + (size_t)w < cap) *pos += (size_t)w;
}

static inline bool sm_ctx_emit_type(SmCtx *c, const SmType *t);

static inline const char *sm_std_proto_abbrev(const char *mod, const char *proto_name);

static inline bool sm_type_is_any_error(const SmType *t) {
    if (!t) return false;
    if (t->kind == SM_TY_EXISTENTIAL && t->nprotos == 1 && t->protos[0]) {
        const SmType *p = t->protos[0];
        if (p->kind == SM_TY_NOMINAL && p->npath == 1 && p->module &&
            strcmp(p->module, "Swift") == 0 && p->path[0].name &&
            strcmp(p->path[0].name, "Error") == 0) {
            return true;
        }
    }
    return false;
}

static inline void sm_proto_sort_key(const SmType *t, const char **out_mod, const char **out_name, bool *out_is_class) {
    *out_mod = "";
    *out_name = "";
    *out_is_class = false;
    if (!t) return;
    if (t->kind == SM_TY_ANYOBJECT) {
        *out_is_class = true;
        *out_mod = "Swift";
        *out_name = "AnyObject";
        return;
    }
    if (t->kind == SM_TY_NOMINAL && t->npath > 0) {
        if (t->path[t->npath - 1].kind_ch == 'C') {
            *out_is_class = true;
        }
        *out_mod = t->module ? t->module : "";
        *out_name = t->path[t->npath - 1].name ? t->path[t->npath - 1].name : "";
    }
}

static inline int sm_proto_sort_cmp(const SmType *a, const SmType *b) {
    const char *ma = "", *na = "", *mb = "", *nb = "";
    bool ca = false, cb = false;
    sm_proto_sort_key(a, &ma, &na, &ca);
    sm_proto_sort_key(b, &mb, &nb, &cb);
    if (ca != cb) return ca ? 1 : -1;
    int mc = strcmp(ma, mb);
    if (mc != 0) return mc;
    return strcmp(na, nb);
}

/* Emit a nominal type path with exact identifier + entity substitution slots. */
static inline bool sm_ctx_emit_nominal_path(SmCtx *c, const char *mod,
                                            const SmNominalSeg *path, int npath) {
    if (!c->ok || !path || npath <= 0) return false;
    const char *mname = (mod && mod[0]) ? mod : c->cur_mod;
    /* Stdlib protocol abbreviations (SQ, SH, SL, SE, Se, ST) never enter sub table. */
    if (npath == 1 && path[0].kind_ch == 'P' && path[0].name) {
        const char *abbr = sm_std_proto_abbrev(mname, path[0].name);
        if (abbr) return sm_ctx_raw(c, abbr);
    }
    /* Find deepest already-substituted entity prefix. */
    int matched = -1;
    int matched_sub = -1;
    char prefix_key[SM_TSUB_KEY_CAP];
    for (int depth = npath - 1; depth >= 0; depth--) {
        size_t kp = 0;
        int w = snprintf(prefix_key, sizeof(prefix_key), "E:%s", mname ? mname : "");
        if (w < 0 || (size_t)w >= sizeof(prefix_key)) continue;
        kp = (size_t)w;
        for (int j = 0; j <= depth; j++) {
            w = snprintf(prefix_key + kp, sizeof(prefix_key) - kp, ".%s:%c",
                         path[j].name ? path[j].name : "", path[j].kind_ch);
            if (w < 0 || kp + (size_t)w >= sizeof(prefix_key)) break;
            kp += (size_t)w;
        }
        int si = sm_tsub_find(&c->subs, prefix_key);
        if (si >= 0) {
            matched = depth;
            matched_sub = si;
            break;
        }
    }
    if (matched == npath - 1) {
        return sm_ctx_sub(c, matched_sub);
    }
    if (matched >= 0) {
        if (!sm_ctx_sub(c, matched_sub)) return false;
    } else if (npath == 1 && path[0].kind_ch == 'P' && path[0].name) {
        /* If both module and protocol identifier are already substituted, emit both
         * substitutions so sm_tsub_emit coalesces them (e.g. AA + AC -> AaC). */
        if (!sm_ctx_module(c, mname)) return false;
        char id_key[SM_TSUB_KEY_CAP];
        snprintf(id_key, sizeof(id_key), "I:%s", path[0].name);
        int isi = sm_tsub_find(&c->subs, id_key);
        if (isi >= 0) {
            return sm_ctx_sub(c, isi);
        }
        if (!sm_ctx_ident(c, path[0].name)) return false;
        sm_tsub_add(&c->subs, id_key);
        return c->ok;
    } else {
        if (!sm_ctx_module(c, mname)) return false;
    }
    for (int i = matched + 1; i < npath; i++) {
        char id_key[SM_TSUB_KEY_CAP];
        snprintf(id_key, sizeof(id_key), "I:%s", path[i].name ? path[i].name : "");
        if (!sm_ctx_ident(c, path[i].name)) return false;
        /* Swift pushes each identifier string and each nominal entity into the sub table.
         * Protocols omit the trailing 'P' kind char in Swift 5+/6.4.4 mangling and do not
         * push a separate entity substitution slot (re-references emit coalesced e.g. AaC). */
        sm_tsub_add(&c->subs, id_key);
        if (path[i].kind_ch != '\0' && path[i].kind_ch != 'P') {
            if (!sm_ctx_ch(c, path[i].kind_ch)) return false;
            size_t kp = 0;
            int w = snprintf(prefix_key, sizeof(prefix_key), "E:%s", mname ? mname : "");
            if (w > 0 && (size_t)w < sizeof(prefix_key)) {
                kp = (size_t)w;
                for (int j = 0; j <= i; j++) {
                    w = snprintf(prefix_key + kp, sizeof(prefix_key) - kp, ".%s:%c",
                                 path[j].name ? path[j].name : "", path[j].kind_ch);
                    if (w > 0 && kp + (size_t)w < sizeof(prefix_key)) kp += (size_t)w;
                }
                sm_tsub_add(&c->subs, prefix_key);
            }
        }
    }
    return c->ok;
}

static inline bool sm_ctx_emit_generic_param(SmCtx *c, int depth, int index) {
    if (!c->ok) return false;
    if (depth == 0 && index == 0) return sm_ctx_ch(c, 'x');
    if (depth == 0) {
        if (!sm_ctx_ch(c, 'q')) return false;
        return (c->ok = sm_emit_index(c->buf, c->cap, &c->pos, index - 1));
    }
    if (!sm_ctx_raw(c, "qd")) return false;
    if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, depth - 1))) return false;
    return (c->ok = sm_emit_index(c->buf, c->cap, &c->pos, index));
}

static inline bool sm_ctx_emit_type_list(SmCtx *c, const SmType *const *tys, int ntys) {
    if (!c->ok) return false;
    if (ntys <= 0) return sm_ctx_ch(c, 'y');
    if (ntys == 1) return sm_ctx_emit_type(c, tys[0]);
    for (int i = 0; i < ntys; i++) {
        if (!sm_ctx_emit_type(c, tys[i])) return false;
        if (i == 0) {
            if (!sm_ctx_ch(c, '_')) return false;
        }
    }
    return sm_ctx_ch(c, 't');
}

static inline bool sm_ctx_emit_type(SmCtx *c, const SmType *t) {
    if (!c->ok || !t) return false;
    switch (t->kind) {
    case SM_TY_VOID:           return sm_ctx_ch(c, 'y');
    case SM_TY_INT:            return sm_ctx_std(c, 'i');
    case SM_TY_DOUBLE:         return sm_ctx_std(c, 'd');
    case SM_TY_FLOAT:          return sm_ctx_std(c, 'f');
    case SM_TY_BOOL:           return sm_ctx_std(c, 'b');
    case SM_TY_STRING:         return sm_ctx_std(c, 'S');
    case SM_TY_UINT:           return sm_ctx_std(c, 'u');
    case SM_TY_CGFLOAT:        return sm_ctx_raw(c, "12CoreGraphics7CGFloatV");
    case SM_TY_INT8:           return sm_ctx_raw(c, "s4Int8V");
    case SM_TY_INT16:          return sm_ctx_raw(c, "s5Int16V");
    case SM_TY_INT32:          return sm_ctx_raw(c, "s5Int32V");
    case SM_TY_INT64:          return sm_ctx_raw(c, "s5Int64V");
    case SM_TY_UINT8:          return sm_ctx_raw(c, "s5UInt8V");
    case SM_TY_UINT16:         return sm_ctx_raw(c, "s6UInt16V");
    case SM_TY_UINT32:         return sm_ctx_raw(c, "s6UInt32V");
    case SM_TY_UINT64:         return sm_ctx_raw(c, "s6UInt64V");
    case SM_TY_UNICODE_SCALAR: return sm_ctx_raw(c, "s7UnicodeO6ScalarV");
    case SM_TY_STATIC_STRING:  return sm_ctx_raw(c, "s12StaticStringV");
    case SM_TY_ANY:            return sm_ctx_raw(c, "yp");
    case SM_TY_ANYOBJECT:      return sm_ctx_raw(c, "yXl");
    case SM_TY_NEVER:          return sm_ctx_raw(c, "s5NeverO");
    case SM_TY_RAW_PTR:        return sm_ctx_raw(c, "SV");
    case SM_TY_MUT_RAW_PTR:    return sm_ctx_raw(c, "Sv");
    case SM_TY_RAW_BUF_PTR:    return sm_ctx_raw(c, "SW");
    case SM_TY_MUT_RAW_BUF_PTR:return sm_ctx_raw(c, "Sw");
    case SM_TY_OPAQUE:         return sm_ctx_raw(c, "Qr");
    case SM_TY_GENERIC_PARAM:
    case SM_TY_PACK_PARAM:
        return sm_ctx_emit_generic_param(c, t->gp_depth, t->gp_index);
    case SM_TY_PACK_EXPANSION: {
        if (!t->inner) return false;
        const SmType *cnt = t->val ? t->val : t->inner;
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        if (!sm_ctx_emit_type(c, cnt)) return false;
        return sm_ctx_raw(c, "Qp");
    }
    case SM_TY_SHARED:
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        return sm_ctx_ch(c, 'h');
    case SM_TY_OWNED:
    case SM_TY_SENDING:
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        return sm_ctx_ch(c, 'n');
    case SM_TY_BORROWING:
        return sm_ctx_emit_type(c, t->inner);
    case SM_TY_NOMINAL: {
        if (t->ngen_args <= 0 && !t->gen_empty_outer && t->ngen_outer_args <= 0) {
            return sm_ctx_emit_nominal_path(c, t->module, t->path, t->npath);
        }
        char key[SM_TSUB_KEY_CAP];
        size_t kp = 0;
        key[0] = '\0';
        sm_type_key(t, key, sizeof(key), &kp);
        int si = sm_tsub_find(&c->subs, key);
        if (si >= 0) return sm_ctx_sub(c, si);
        if (!sm_ctx_emit_nominal_path(c, t->module, t->path, t->npath)) return false;
        if (!sm_ctx_ch(c, 'y')) return false;
        if (t->ngen_outer_args > 0) {
            for (int i = 0; i < t->ngen_outer_args; i++) {
                if (!sm_ctx_emit_type(c, t->gen_outer_args[i])) return false;
            }
            if (!sm_ctx_ch(c, '_')) return false;
        } else if (t->gen_empty_outer) {
            if (!sm_ctx_ch(c, '_')) return false;
        }
        for (int i = 0; i < t->ngen_args; i++) {
            if (!sm_ctx_emit_type(c, t->gen_args[i])) return false;
        }
        if (!sm_ctx_ch(c, 'G')) return false;
        sm_tsub_add(&c->subs, key);
        return true;
    }
    case SM_TY_DEP_MEMBER: {
        char key[SM_TSUB_KEY_CAP];
        size_t kp = 0;
        key[0] = '\0';
        sm_type_key(t, key, sizeof(key), &kp);
        int si = sm_tsub_find(&c->subs, key);
        if (si >= 0) return sm_ctx_sub(c, si);

        int nseg = (t->dep_path && t->ndep_path > 0) ? t->ndep_path : 1;
        if (nseg == 1) {
            const char *seg = (t->dep_path && t->ndep_path == 1) ? t->dep_path[0] : t->dep_name;
            if (!seg || !seg[0]) return false;
            char id_key[SM_TSUB_KEY_CAP];
            snprintf(id_key, sizeof(id_key), "I:%s", seg);
            int isi = sm_tsub_find(&c->subs, id_key);
            if (isi >= 0) {
                if (!sm_ctx_sub(c, isi)) return false;
            } else {
                if (!sm_ctx_ident(c, seg)) return false;
                sm_tsub_add(&c->subs, id_key);
            }
            if (!t->dep_base || (t->dep_base->kind == SM_TY_GENERIC_PARAM &&
                                 t->dep_base->gp_depth == 0 && t->dep_base->gp_index == 0)) {
                if (!sm_ctx_raw(c, "Qz")) return false;
            } else if (t->dep_base->kind == SM_TY_GENERIC_PARAM && t->dep_base->gp_depth == 0) {
                if (!sm_ctx_raw(c, "Qy")) return false;
                if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, t->dep_base->gp_index - 1))) return false;
            } else if (t->dep_base->kind == SM_TY_GENERIC_PARAM) {
                if (!sm_ctx_raw(c, "Qy")) return false;
                if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, t->dep_base->gp_depth))) return false;
                if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, t->dep_base->gp_index))) return false;
            } else {
                if (!sm_ctx_ch(c, 'Q')) return false;
                if (!sm_ctx_emit_type(c, t->dep_base)) return false;
            }
        } else {
            for (int i = 0; i < nseg; i++) {
                const char *seg = t->dep_path[i];
                if (!seg || !seg[0]) return false;
                char id_key[SM_TSUB_KEY_CAP];
                snprintf(id_key, sizeof(id_key), "I:%s", seg);
                int isi = sm_tsub_find(&c->subs, id_key);
                if (isi >= 0) {
                    if (!sm_ctx_sub(c, isi)) return false;
                } else {
                    if (!sm_ctx_ident(c, seg)) return false;
                    sm_tsub_add(&c->subs, id_key);
                }
                if (i == 0) {
                    if (!sm_ctx_ch(c, '_')) return false;
                }
            }
            if (!t->dep_base || (t->dep_base->kind == SM_TY_GENERIC_PARAM &&
                                 t->dep_base->gp_depth == 0 && t->dep_base->gp_index == 0)) {
                if (!sm_ctx_raw(c, "QZ")) return false;
            } else if (t->dep_base->kind == SM_TY_GENERIC_PARAM && t->dep_base->gp_depth == 0) {
                if (!sm_ctx_raw(c, "QY")) return false;
                if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, t->dep_base->gp_index - 1))) return false;
            } else {
                if (!sm_ctx_ch(c, 'Q')) return false;
                if (!sm_ctx_emit_type(c, t->dep_base)) return false;
            }
        }
        sm_tsub_add(&c->subs, key);
        return true;
    }
    case SM_TY_OPTIONAL: {
        char key[SM_TSUB_KEY_CAP];
        size_t kp = 0;
        key[0] = '\0';
        sm_type_key(t, key, sizeof(key), &kp);
        int si = sm_tsub_find(&c->subs, key);
        if (si >= 0) return sm_ctx_sub(c, si);
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        if (!sm_ctx_raw(c, "Sg")) return false;
        sm_tsub_add(&c->subs, key);
        return true;
    }
    case SM_TY_ARRAY:
    case SM_TY_SET:
    case SM_TY_PTR:
    case SM_TY_MUT_PTR:
    case SM_TY_BUF_PTR:
    case SM_TY_MUT_BUF_PTR: {
        const char *bare = (t->kind == SM_TY_ARRAY)       ? "Sa" :
                           (t->kind == SM_TY_SET)         ? "Sh" :
                           (t->kind == SM_TY_PTR)         ? "SP" :
                           (t->kind == SM_TY_MUT_PTR)     ? "Sp" :
                           (t->kind == SM_TY_BUF_PTR)     ? "SR" : "Sr";
        if (!t->inner) return sm_ctx_raw(c, bare);
        const char *pfx = (t->kind == SM_TY_ARRAY)       ? "Say" :
                          (t->kind == SM_TY_SET)         ? "Shy" :
                          (t->kind == SM_TY_PTR)         ? "SPy" :
                          (t->kind == SM_TY_MUT_PTR)     ? "Spy" :
                          (t->kind == SM_TY_BUF_PTR)     ? "SRy" : "Sry";
        char key[SM_TSUB_KEY_CAP];
        size_t kp = 0;
        key[0] = '\0';
        sm_type_key(t, key, sizeof(key), &kp);
        int si = sm_tsub_find(&c->subs, key);
        if (si >= 0) return sm_ctx_sub(c, si);
        if (!sm_ctx_raw(c, pfx)) return false;
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        if (!sm_ctx_ch(c, 'G')) return false;
        sm_tsub_add(&c->subs, key);
        return true;
    }
    case SM_TY_DICT:
    case SM_TY_RESULT: {
        const char *pfx = (t->kind == SM_TY_DICT) ? "SDy" : "s6ResultOy";
        char key[SM_TSUB_KEY_CAP];
        size_t kp = 0;
        key[0] = '\0';
        sm_type_key(t, key, sizeof(key), &kp);
        int si = sm_tsub_find(&c->subs, key);
        if (si >= 0) return sm_ctx_sub(c, si);
        if (!sm_ctx_raw(c, pfx)) return false;
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        if (!sm_ctx_emit_type(c, t->val)) return false;
        if (!sm_ctx_ch(c, 'G')) return false;
        sm_tsub_add(&c->subs, key);
        return true;
    }
    case SM_TY_EXISTENTIAL: {
        if (t->nprotos <= 0) return sm_ctx_raw(c, "yp");
        const SmType *sorted[16];
        const SmType *superclass = NULL;
        bool has_anyobject = false;
        int np = 0;
        for (int i = 0; i < t->nprotos; i++) {
            const SmType *p = t->protos[i];
            if (!p) continue;
            if (p->kind == SM_TY_ANYOBJECT) {
                has_anyobject = true;
                continue;
            }
            if (p->kind == SM_TY_NOMINAL && p->npath > 0 && p->path[p->npath - 1].kind_ch == 'C') {
                superclass = p;
                continue;
            }
            if (np < 16) sorted[np++] = p;
        }
        if (np == 0) {
            if (superclass) return sm_ctx_emit_type(c, superclass);
            return sm_ctx_raw(c, has_anyobject ? "yXl" : "yp");
        }
        /* Canonical lexicographical sort by (module, name) matching Swift 6.4.4. */
        for (int i = 1; i < np; i++) {
            const SmType *cur = sorted[i];
            int j = i - 1;
            while (j >= 0 && sm_proto_sort_cmp(sorted[j], cur) > 0) {
                sorted[j + 1] = sorted[j];
                j--;
            }
            sorted[j + 1] = cur;
        }
        for (int i = 0; i < np; i++) {
            if (!sm_ctx_emit_type(c, sorted[i])) return false;
            if (i == 0) {
                if (!sm_ctx_ch(c, '_')) return false;
            }
        }
        if (superclass) {
            if (!sm_ctx_emit_type(c, superclass)) return false;
            return sm_ctx_raw(c, "Xc");
        }
        if (has_anyobject) {
            return sm_ctx_raw(c, "Xl");
        }
        return sm_ctx_ch(c, 'p');
    }
    case SM_TY_TUPLE: {
        if (t->ntuple_elems <= 0) return sm_ctx_ch(c, 'y');
        for (int i = 0; i < t->ntuple_elems; i++) {
            if (!sm_ctx_emit_type(c, t->tuple_elems[i].type)) return false;
            if (t->tuple_elems[i].label && t->tuple_elems[i].label[0]) {
                if (!sm_ctx_ident(c, t->tuple_elems[i].label)) return false;
            }
            if (i == 0) {
                if (!sm_ctx_ch(c, '_')) return false;
            }
        }
        return sm_ctx_ch(c, 't');
    }
    case SM_TY_CLOSURE: {
        if (!sm_ctx_emit_type(c, t->fn_ret)) return false;
        if (t->nfn_params <= 0) {
            if (!sm_ctx_ch(c, 'y')) return false;
        } else if (t->nfn_params == 1) {
            if (!sm_ctx_emit_type(c, t->fn_params[0])) return false;
            if (t->fn_param_ownerships) {
                SmParamOwnership ow = t->fn_param_ownerships[0];
                if (ow == SM_OWN_INOUT) {
                    if (!sm_ctx_ch(c, 'z')) return false;
                } else if (ow == SM_OWN_SHARED) {
                    if (!sm_ctx_ch(c, 'h')) return false;
                } else if (ow == SM_OWN_CONSUMING || ow == SM_OWN_OWNED) {
                    if (!sm_ctx_ch(c, 'n')) return false;
                } else if (ow == SM_OWN_SENDING) {
                    if (!sm_ctx_raw(c, "nYu")) return false;
                }
            }
        } else {
            for (int i = 0; i < t->nfn_params; i++) {
                if (!sm_ctx_emit_type(c, t->fn_params[i])) return false;
                if (t->fn_param_ownerships) {
                    SmParamOwnership ow = t->fn_param_ownerships[i];
                    if (ow == SM_OWN_INOUT) {
                        if (!sm_ctx_ch(c, 'z')) return false;
                    } else if (ow == SM_OWN_SHARED) {
                        if (!sm_ctx_ch(c, 'h')) return false;
                    } else if (ow == SM_OWN_CONSUMING || ow == SM_OWN_OWNED) {
                        if (!sm_ctx_ch(c, 'n')) return false;
                    } else if (ow == SM_OWN_SENDING) {
                        if (!sm_ctx_raw(c, "nYu")) return false;
                    }
                }
                if (i == 0) {
                    if (!sm_ctx_ch(c, '_')) return false;
                }
            }
            if (!sm_ctx_ch(c, 't')) return false;
        }
        if (t->fn_async) {
            if (!sm_ctx_raw(c, "Ya")) return false;
        }
        if (t->fn_sendable) {
            if (!sm_ctx_raw(c, "Yb")) return false;
        }
        if (t->fn_error_ty) {
            if (t->fn_error_ty->kind == SM_TY_NEVER) {
                /* throws(Never) erases to non-throwing */
            } else if (sm_type_is_any_error(t->fn_error_ty)) {
                if (!sm_ctx_ch(c, 'K')) return false;
            } else {
                if (!sm_ctx_emit_type(c, t->fn_error_ty)) return false;
                if (!sm_ctx_raw(c, "YK")) return false;
            }
        } else if (t->fn_throws) {
            if (!sm_ctx_ch(c, 'K')) return false;
        }
        if (t->fn_main_actor) {
            if (!sm_ctx_raw(c, "ScMYc")) return false;
        }
        if (t->fn_sending_ret) {
            if (!sm_ctx_raw(c, "YT")) return false;
        }
        return sm_ctx_raw(c, t->fn_escaping ? "c" : "XE");
    }
    case SM_TY_INOUT:
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        return sm_ctx_ch(c, 'z');
    case SM_TY_METATYPE:
        if (!sm_ctx_emit_type(c, t->inner)) return false;
        return sm_ctx_ch(c, 'm');
    }
    return false;
}

typedef struct {
    const char *label; /* NULL or "" for "_" */
    const SmType *type;
} SmParamSpec;

typedef struct {
    const SmType *subject;
    const SmType *constraint; /* protocol conformance or same-type target */
    bool is_same_type;        /* true => Rsz, false => Rz */
} SmGenReqSpec;

typedef struct {
    const char *module;
    const SmNominalSeg *owner; /* NULL for free function */
    int nowner;
    bool is_extension;
    const SmType *ext_type;        /* optional extended type (for stdlib/generic ext) */
    const SmGenReqSpec *ext_reqs;
    int next_reqs;
    const char *name;
    const SmParamSpec *params;
    int nparams;
    const SmType *ret_ty;
    bool is_static;
    bool is_async;
    bool is_throws;
    const SmType *error_ty;        /* non-NULL => typed throws */
    int ngen_params;
    const SmGenReqSpec *gen_reqs;
    int ngen_reqs;
} SmFuncSpec;

typedef struct {
    const char *module;
    const SmNominalSeg *owner;
    int nowner;
    const char *name;          /* property name (NULL/empty for init/deinit) */
    const SmType *prop_ty;     /* property type (ignored for deinit/dealloc/Wz/WZ) */
    SmAccessorKind kind;
    const SmParamSpec *params; /* for init (cfC / fC / fc) */
    int nparams;
} SmAccessorSpec;

static inline bool sm_mangle_type(char *buf, size_t cap, const SmType *t, const char *cur_mod) {
    SmCtx c;
    sm_ctx_init(&c, buf, cap, cur_mod);
    if (!sm_ctx_emit_type(&c, t)) return false;
    return c.ok;
}

static inline bool sm_mangle_type_symbol(char *buf, size_t cap, const SmType *t,
                                         const char *cur_mod, const char *suffix) {
    SmCtx c;
    sm_ctx_init(&c, buf, cap, cur_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_type(&c, t)) return false;
    if (suffix && *suffix) {
        if (!sm_ctx_raw(&c, suffix)) return false;
    }
    return c.ok;
}

static inline SmGenReqKind sm_effective_req_kind(const SmGenReqSpec *r, SmGenReqKind explicit_kind) {
    if (explicit_kind != SM_GEN_REQ_CONFORM) return explicit_kind;
    return r->is_same_type ? SM_GEN_REQ_SAME_TYPE : SM_GEN_REQ_CONFORM;
}

typedef struct {
    const SmGenReqSpec *spec;
    SmGenReqKind kind;
} SmSortedReq;

static inline int sm_gen_req_group_rank(const SmSortedReq *r) {
    if (r->kind == SM_GEN_REQ_PACK) return 0;
    if (r->kind == SM_GEN_REQ_SAME_SHAPE) return 1;
    if (r->spec->subject && r->spec->subject->kind == SM_TY_DEP_MEMBER) {
        return (r->kind == SM_GEN_REQ_SAME_TYPE) ? 4 : 3;
    }
    return 2;
}

static inline int sm_gen_req_cmp(const SmSortedReq *a, const SmSortedReq *b) {
    int ga = sm_gen_req_group_rank(a);
    int gb = sm_gen_req_group_rank(b);
    if (ga != gb) return (ga < gb) ? -1 : 1;

    int da = 0, ia = 0, db = 0, ib = 0;
    if (a->spec->subject) {
        const SmType *sa = (a->spec->subject->kind == SM_TY_DEP_MEMBER && a->spec->subject->dep_base) ? a->spec->subject->dep_base : a->spec->subject;
        da = sa->gp_depth; ia = sa->gp_index;
    }
    if (b->spec->subject) {
        const SmType *sb = (b->spec->subject->kind == SM_TY_DEP_MEMBER && b->spec->subject->dep_base) ? b->spec->subject->dep_base : b->spec->subject;
        db = sb->gp_depth; ib = sb->gp_index;
    }
    if (da != db) return (da < db) ? -1 : 1;
    if (ia != ib) return (ia < ib) ? -1 : 1;

    if (a->kind != b->kind) return (a->kind < b->kind) ? -1 : 1;
    if (a->kind == SM_GEN_REQ_CONFORM) {
        return sm_proto_sort_cmp(a->spec->constraint, b->spec->constraint);
    }
    return 0;
}

static inline bool sm_emit_gen_req_subject_idx(SmCtx *c, const SmType *subj) {
    if (!subj || (subj->kind == SM_TY_GENERIC_PARAM && subj->gp_depth == 0 && subj->gp_index == 0) ||
        (subj->kind == SM_TY_PACK_PARAM && subj->gp_depth == 0 && subj->gp_index == 0)) {
        return sm_ctx_ch(c, 'z');
    }
    if ((subj->kind == SM_TY_GENERIC_PARAM || subj->kind == SM_TY_PACK_PARAM) && subj->gp_depth == 0) {
        return (c->ok = sm_emit_index(c->buf, c->cap, &c->pos, subj->gp_index - 1));
    }
    return sm_ctx_emit_type(c, subj);
}

static inline bool sm_emit_gen_reqs_ex(SmCtx *c, int ngen_params,
                                       const SmGenReqSpec *reqs,
                                       const SmGenReqKind *req_kinds,
                                       int nreqs) {
    if (!c->ok) return false;
    if (ngen_params <= 0 && nreqs <= 0) return true;

    /* Copy and canonically sort requirements (up to 32) matching Swift 6.4.4. */
    SmSortedReq ordered[32];
    int n = (nreqs <= 32) ? nreqs : 32;
    for (int i = 0; i < n; i++) {
        SmGenReqKind ek = req_kinds ? req_kinds[i] : SM_GEN_REQ_CONFORM;
        ordered[i].spec = &reqs[i];
        ordered[i].kind = sm_effective_req_kind(&reqs[i], ek);
    }
    for (int i = 1; i < n; i++) {
        SmSortedReq cur = ordered[i];
        int j = i - 1;
        while (j >= 0 && sm_gen_req_cmp(&ordered[j], &cur) > 0) {
            ordered[j + 1] = ordered[j];
            j--;
        }
        ordered[j + 1] = cur;
    }

    for (int i = 0; i < n; i++) {
        const SmGenReqSpec *r = ordered[i].spec;
        const SmType *subj = r->subject;
        SmGenReqKind kind = ordered[i].kind;

        if (kind == SM_GEN_REQ_PACK) {
            if (!sm_ctx_raw(c, "Rv")) return false;
            if (!sm_emit_gen_req_subject_idx(c, subj)) return false;
            continue;
        }
        if (kind == SM_GEN_REQ_SAME_SHAPE) {
            if (!sm_ctx_emit_type(c, r->constraint)) return false;
            if (!sm_ctx_raw(c, "Rh")) return false;
            if (!sm_emit_gen_req_subject_idx(c, subj)) return false;
            continue;
        }

        if (!sm_ctx_emit_type(c, r->constraint)) return false;

        if (subj && subj->kind == SM_TY_DEP_MEMBER) {
            int nseg = (subj->dep_path && subj->ndep_path > 0) ? subj->ndep_path : 1;
            const SmType *base = subj->dep_base;
            if (kind == SM_GEN_REQ_CONFORM) {
                char key[SM_TSUB_KEY_CAP];
                size_t kp = 0;
                key[0] = '\0';
                sm_type_key(subj, key, sizeof(key), &kp);
                int si = sm_tsub_find(&c->subs, key);
                if (si >= 0) {
                    if (!sm_ctx_sub(c, si)) return false;
                    if (!sm_ctx_raw(c, "RQ")) return false;
                    continue;
                }
                for (int s = 0; s < nseg; s++) {
                    const char *seg = (subj->dep_path && subj->ndep_path > 0) ? subj->dep_path[s] : subj->dep_name;
                    if (!sm_ctx_ident(c, seg)) return false;
                    if (nseg > 1 && s == 0) {
                        if (!sm_ctx_ch(c, '_')) return false;
                    }
                }
                if (!sm_ctx_raw(c, (nseg > 1) ? "RP" : "Rp")) return false;
                if (!sm_emit_gen_req_subject_idx(c, base)) return false;
                continue;
            }
            /* Same-type requirement on dependent member: Rt<idx> uses identifier subs (I:name). */
            bool all_single_sub = false;
            if (nseg == 1) {
                const char *seg = (subj->dep_path && subj->ndep_path > 0) ? subj->dep_path[0] : subj->dep_name;
                char id_key[SM_TSUB_KEY_CAP];
                snprintf(id_key, sizeof(id_key), "I:%s", seg ? seg : "");
                int isi = sm_tsub_find(&c->subs, id_key);
                if (isi >= 0) {
                    if (!sm_ctx_sub(c, isi)) return false;
                    all_single_sub = true;
                }
            }
            if (!all_single_sub) {
                for (int s = 0; s < nseg; s++) {
                    const char *seg = (subj->dep_path && subj->ndep_path > 0) ? subj->dep_path[s] : subj->dep_name;
                    char id_key[SM_TSUB_KEY_CAP];
                    snprintf(id_key, sizeof(id_key), "I:%s", seg ? seg : "");
                    int isi = sm_tsub_find(&c->subs, id_key);
                    if (isi >= 0) {
                        if (!sm_ctx_sub(c, isi)) return false;
                    } else {
                        if (!sm_ctx_ident(c, seg)) return false;
                        sm_tsub_add(&c->subs, id_key);
                    }
                    if (nseg > 1 && s == 0) {
                        if (!sm_ctx_ch(c, '_')) return false;
                    }
                }
            }
            if (!sm_ctx_raw(c, (nseg > 1) ? "RT" : "Rt")) return false;
            if (!sm_emit_gen_req_subject_idx(c, base)) return false;
            continue;
        }
        if (!sm_ctx_raw(c, (kind == SM_GEN_REQ_SAME_TYPE) ? "Rs" : "R")) return false;
        if (!sm_emit_gen_req_subject_idx(c, subj)) return false;
    }
    if (ngen_params <= 1) return sm_ctx_ch(c, 'l');
    if (!sm_ctx_ch(c, 'r')) return false;
    if (!(c->ok = sm_emit_index(c->buf, c->cap, &c->pos, ngen_params - 1))) return false;
    return sm_ctx_ch(c, 'l');
}

static inline bool sm_emit_gen_reqs(SmCtx *c, int ngen_params,
                                    const SmGenReqSpec *reqs, int nreqs) {
    return sm_emit_gen_reqs_ex(c, ngen_params, reqs, NULL, nreqs);
}

static inline bool sm_mangle_func_ex(char *buf, size_t cap, const SmFuncSpec *fn,
                                     const SmParamOwnership *param_ownerships,
                                     const SmGenReqKind *gen_req_kinds) {
    if (!fn || !fn->module || !fn->name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, fn->module);
    if (!sm_ctx_raw(&c, "_$s")) return false;

    if (fn->is_extension && fn->ext_type) {
        if (!sm_ctx_emit_type(&c, fn->ext_type)) return false;
        if (!sm_ctx_module(&c, fn->module)) return false;
        for (int i = 0; i < fn->next_reqs; i++) {
            if (!sm_ctx_emit_type(&c, fn->ext_reqs[i].constraint)) return false;
            if (!sm_ctx_raw(&c, fn->ext_reqs[i].is_same_type ? "Rs" : "R")) return false;
            if (fn->ext_reqs[i].subject && fn->ext_reqs[i].subject->kind == SM_TY_GENERIC_PARAM &&
                fn->ext_reqs[i].subject->gp_depth == 0 && fn->ext_reqs[i].subject->gp_index == 0) {
                if (!sm_ctx_ch(&c, 'z')) return false;
            } else {
                if (!sm_ctx_emit_type(&c, fn->ext_reqs[i].subject)) return false;
            }
        }
        if (fn->next_reqs > 0) {
            if (!sm_ctx_ch(&c, 'l')) return false;
        }
        if (!sm_ctx_ch(&c, 'E')) return false;
    } else {
        if (fn->owner && fn->nowner > 0) {
            if (!sm_ctx_emit_nominal_path(&c, fn->module, fn->owner, fn->nowner)) return false;
        } else {
            if (!sm_ctx_module(&c, fn->module)) return false;
        }
    }

    /* Function name (also enters substitution table in Swift mangling). */
    char fn_key[SM_TSUB_KEY_CAP];
    snprintf(fn_key, sizeof(fn_key), "F:%s", fn->name);
    if (!sm_ctx_ident(&c, fn->name)) return false;
    sm_tsub_add(&c.subs, fn_key);

    /* Argument labels (Swift ASTMangler rule: if nparams > 0 and all labels are
     * unlabeled, emit a single 'y'; if any label is non-empty, emit labels with
     * '_' for unlabeled slots). */
    if (fn->nparams > 0) {
        bool any_label = false;
        for (int i = 0; i < fn->nparams; i++) {
            if (fn->params[i].label && fn->params[i].label[0]) { any_label = true; break; }
        }
        if (!any_label) {
            if (!sm_ctx_ch(&c, 'y')) return false;
        } else {
            for (int i = 0; i < fn->nparams; i++) {
                if (fn->params[i].label && fn->params[i].label[0]) {
                    if (!sm_ctx_ident(&c, fn->params[i].label)) return false;
                } else {
                    if (!sm_ctx_ch(&c, '_')) return false;
                }
            }
        }
    }

    /* Return type (or Qr for opaque return). */
    if (!fn->ret_ty) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else {
        if (!sm_ctx_emit_type(&c, fn->ret_ty)) return false;
    }

    /* Parameter types (single tuple or labeled single param gets wrapped in _t). */
    if (fn->nparams <= 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else if (fn->nparams == 1 && fn->params[0].type &&
               fn->params[0].type->kind != SM_TY_TUPLE &&
               !(fn->params[0].label && fn->params[0].label[0])) {
        if (!sm_ctx_emit_type(&c, fn->params[0].type)) return false;
        SmParamOwnership ow = param_ownerships ? param_ownerships[0] : SM_OWN_DEFAULT;
        switch (ow) {
        case SM_OWN_INOUT:     if (!sm_ctx_ch(&c, 'z')) return false; break;
        case SM_OWN_SHARED:    if (!sm_ctx_ch(&c, 'h')) return false; break;
        case SM_OWN_CONSUMING:
        case SM_OWN_OWNED:
        case SM_OWN_SENDING:   if (!sm_ctx_ch(&c, 'n')) return false; break;
        case SM_OWN_BORROWING:
        case SM_OWN_DEFAULT:   break;
        }
    } else {
        for (int i = 0; i < fn->nparams; i++) {
            if (!sm_ctx_emit_type(&c, fn->params[i].type)) return false;
            SmParamOwnership ow = param_ownerships ? param_ownerships[i] : SM_OWN_DEFAULT;
            switch (ow) {
            case SM_OWN_INOUT:     if (!sm_ctx_ch(&c, 'z')) return false; break;
            case SM_OWN_SHARED:    if (!sm_ctx_ch(&c, 'h')) return false; break;
            case SM_OWN_CONSUMING:
            case SM_OWN_OWNED:
            case SM_OWN_SENDING:   if (!sm_ctx_ch(&c, 'n')) return false; break;
            case SM_OWN_BORROWING:
            case SM_OWN_DEFAULT:   break;
            }
            if (i == 0) {
                if (!sm_ctx_ch(&c, '_')) return false;
            }
        }
        if (!sm_ctx_ch(&c, 't')) return false;
    }

    /* Async / throws / typed throws effects precede the generic signature. */
    if (fn->is_async) {
        if (!sm_ctx_raw(&c, "Ya")) return false;
    }
    if (fn->error_ty) {
        if (fn->error_ty->kind == SM_TY_NEVER) {
            /* throws(Never) erases to non-throwing */
        } else if (sm_type_is_any_error(fn->error_ty)) {
            if (!sm_ctx_ch(&c, 'K')) return false;
        } else {
            if (!sm_ctx_emit_type(&c, fn->error_ty)) return false;
            if (!sm_ctx_raw(&c, "YK")) return false;
        }
    } else if (fn->is_throws) {
        if (!sm_ctx_ch(&c, 'K')) return false;
    }

    /* Generic signature (requirements + r<n>_l / l). */
    if (fn->ngen_params > 0 || fn->ngen_reqs > 0) {
        if (!sm_emit_gen_reqs_ex(&c, fn->ngen_params, fn->gen_reqs, gen_req_kinds, fn->ngen_reqs)) return false;
    }

    if (!sm_ctx_ch(&c, 'F')) return false;
    if (fn->is_static) {
        if (!sm_ctx_ch(&c, 'Z')) return false;
    }
    return c.ok;
}

static inline bool sm_mangle_func(char *buf, size_t cap, const SmFuncSpec *fn) {
    return sm_mangle_func_ex(buf, cap, fn, NULL, NULL);
}

/* ---- Wave-28F Subscript Mangling ---- */
typedef struct {
    const char *module;
    const SmNominalSeg *owner;
    int nowner;
    const SmParamSpec *params;
    int nparams;
    const SmType *ret_ty;
    SmAccessorKind kind; /* SM_ACC_IG, SM_ACC_IS, SM_ACC_IM, SM_ACC_IR, SM_ACC_IPMV, *Z, *_RESUME */
    int ngen_params;
    const SmGenReqSpec *gen_reqs;
    int ngen_reqs;
    const SmParamOwnership *param_ownerships;
    const SmGenReqKind *gen_req_kinds;
} SmSubscriptSpec;

static inline bool sm_mangle_subscript(char *buf, size_t cap, const SmSubscriptSpec *sub) {
    if (!sub || !sub->module || !sub->owner || sub->nowner <= 0) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, sub->module);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_nominal_path(&c, sub->module, sub->owner, sub->nowner)) return false;

    bool any_label = false;
    for (int i = 0; i < sub->nparams; i++) {
        if (sub->params[i].label && sub->params[i].label[0]) { any_label = true; break; }
    }
    if (sub->nparams > 0) {
        if (!any_label) {
            if (!sm_ctx_ch(&c, 'y')) return false;
        } else {
            for (int i = 0; i < sub->nparams; i++) {
                if (sub->params[i].label && sub->params[i].label[0]) {
                    if (!sm_ctx_ident(&c, sub->params[i].label)) return false;
                } else {
                    if (!sm_ctx_ch(&c, '_')) return false;
                }
            }
        }
    }

    if (!sub->ret_ty) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else {
        if (!sm_ctx_emit_type(&c, sub->ret_ty)) return false;
    }

    if (sub->nparams <= 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else if (sub->nparams == 1 && sub->params[0].type &&
               sub->params[0].type->kind != SM_TY_TUPLE && !any_label) {
        if (!sm_ctx_emit_type(&c, sub->params[0].type)) return false;
    } else {
        for (int i = 0; i < sub->nparams; i++) {
            if (!sm_ctx_emit_type(&c, sub->params[i].type)) return false;
            if (i == 0) {
                if (!sm_ctx_ch(&c, '_')) return false;
            }
        }
        if (!sm_ctx_ch(&c, 't')) return false;
    }

    if (!sm_ctx_ch(&c, 'c')) return false;
    if (sub->ngen_params > 0 || sub->ngen_reqs > 0) {
        if (!sm_emit_gen_reqs_ex(&c, sub->ngen_params, sub->gen_reqs, sub->gen_req_kinds, sub->ngen_reqs)) return false;
        if (!sm_ctx_ch(&c, 'u')) return false;
    }
    return sm_ctx_raw(&c, sm_accessor_suffix(sub->kind));
}

static inline bool sm_mangle_accessor(char *buf, size_t cap, const SmAccessorSpec *acc) {
    if (!acc || !acc->module) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, acc->module);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (acc->owner && acc->nowner > 0) {
        if (!sm_ctx_emit_nominal_path(&c, acc->module, acc->owner, acc->nowner)) return false;
    } else {
        if (!sm_ctx_module(&c, acc->module)) return false;
    }

    if (acc->kind == SM_ACC_DEINIT || acc->kind == SM_ACC_DEALLOC) {
        return sm_ctx_raw(&c, sm_accessor_suffix(acc->kind));
    }
    if (acc->kind == SM_ACC_ALLOC_INIT || acc->kind == SM_ACC_INIT || acc->kind == SM_ACC_INIT_IMPL) {
        for (int i = 0; i < acc->nparams; i++) {
            if (acc->params[i].label && acc->params[i].label[0]) {
                if (!sm_ctx_ident(&c, acc->params[i].label)) return false;
            }
        }
        /* Owner type substitution (AC) as init return type. */
        if (acc->owner && acc->nowner > 0) {
            if (!sm_ctx_emit_nominal_path(&c, acc->module, acc->owner, acc->nowner)) return false;
        }
        if (acc->nparams <= 0) {
            if (!sm_ctx_ch(&c, 'y')) return false;
        } else {
            for (int i = 0; i < acc->nparams; i++) {
                if (!sm_ctx_emit_type(&c, acc->params[i].type)) return false;
                if (i == 0) {
                    if (!sm_ctx_ch(&c, '_')) return false;
                }
            }
            if (!sm_ctx_ch(&c, 't')) return false;
        }
        return sm_ctx_raw(&c, sm_accessor_suffix(acc->kind));
    }

    if (!acc->name || !acc->name[0]) return false;
    if (!sm_ctx_ident(&c, acc->name)) return false;
    if (acc->kind == SM_ACC_WZ || acc->kind == SM_ACC_WZ_INIT || acc->kind == SM_ACC_WZ_UNDERSCORE) {
        return sm_ctx_raw(&c, sm_accessor_suffix(acc->kind));
    }
    if (acc->prop_ty) {
        if (!sm_ctx_emit_type(&c, acc->prop_ty)) return false;
    }
    return sm_ctx_raw(&c, sm_accessor_suffix(acc->kind));
}

/* ============================================================================
 * Wave-24D Swift 6.4.4 Extended Mangling Helpers
 *   - Operators (infix oi, prefix op, postfix oP)
 *   - Default-argument generators (fA_, fA0_, fA1_, ... and init cfcfA_...)
 *   - Protocol descriptors (Mp, TL, PTl, Tb), conformances (Mc, WP, Wl, Wb, MA)
 *   - Protocol witness thunks (TW) for methods, operators, and getters
 *   - Opaque return descriptors (QOMQ, vpQOMQ)
 *   - Async function pointer tuple (Tu) & resume funclets (TY<n>_)
 *   - Curry / partial-apply / reabstraction thunks (cfu_, cfu0_, TA)
 * ============================================================================ */

typedef enum {
    SM_OP_NONE = 0,
    SM_OP_INFIX,   /* oi */
    SM_OP_PREFIX,  /* op */
    SM_OP_POSTFIX, /* oP */
} SmOperatorKind;

static inline char sm_operator_char_code(char ch) {
    switch (ch) {
    case '/': return 'd';
    case '=': return 'e';
    case '>': return 'g';
    case '<': return 'l';
    case '&': return 'a';
    case '-': return 's';
    case '+': return 'p';
    case '*': return 'm';
    case '%': return 'r';
    case '~': return 't';
    case '!': return 'n';
    case '^': return 'x';
    case '|': return 'o';
    case '.': return 'z';
    case '?': return 'q';
    default:  return 0;
    }
}

static inline bool sm_mangle_operator_name(char *out, size_t cap, const char *op) {
    if (!out || cap < 2 || !op || !op[0]) return false;
    size_t len = strlen(op);
    if (len >= cap) return false;
    for (size_t i = 0; i < len; i++) {
        char code = sm_operator_char_code(op[i]);
        if (!code) return false;
        out[i] = code;
    }
    out[len] = '\0';
    return true;
}

static inline const char *sm_std_proto_abbrev(const char *mod, const char *proto_name) {
    if (!proto_name) return NULL;
    if (mod && strcmp(mod, "Swift") == 0) {
        if (strcmp(proto_name, "Equatable") == 0)   return "SQ";
        if (strcmp(proto_name, "Hashable") == 0)    return "SH";
        if (strcmp(proto_name, "Comparable") == 0)  return "SL";
        if (strcmp(proto_name, "Encodable") == 0)   return "SE";
        if (strcmp(proto_name, "Decodable") == 0)   return "Se";
        if (strcmp(proto_name, "Sequence") == 0)    return "ST";
    }
    return NULL;
}

static inline bool sm_ctx_emit_protocol(SmCtx *c, const char *proto_mod, const char *proto_name,
                                        bool include_p_suffix) {
    const char *abbr = sm_std_proto_abbrev(proto_mod, proto_name);
    if (abbr) return sm_ctx_raw(c, abbr);
    if (!include_p_suffix) {
        SmNominalSeg seg = { proto_name, 'P' };
        return sm_ctx_emit_nominal_path(c, proto_mod, &seg, 1);
    }
    if (!sm_ctx_module(c, proto_mod)) return false;
    char id_key[SM_TSUB_KEY_CAP];
    snprintf(id_key, sizeof(id_key), "I:%s", proto_name ? proto_name : "");
    int si = sm_tsub_find(&c->subs, id_key);
    if (si >= 0) {
        if (!sm_ctx_sub(c, si)) return false;
    } else {
        if (!sm_ctx_ident(c, proto_name)) return false;
        sm_tsub_add(&c->subs, id_key);
    }
    return sm_ctx_ch(c, 'P');
}

static inline bool sm_mangle_operator_func(char *buf, size_t cap, const SmFuncSpec *fn,
                                           const char *op, SmOperatorKind op_kind) {
    if (!fn || !fn->module || !op || op_kind == SM_OP_NONE) return false;
    char encoded[64];
    if (!sm_mangle_operator_name(encoded, sizeof(encoded), op)) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, fn->module);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (fn->owner && fn->nowner > 0) {
        if (!sm_ctx_emit_nominal_path(&c, fn->module, fn->owner, fn->nowner)) return false;
    } else {
        if (!sm_ctx_module(&c, fn->module)) return false;
    }
    if (!sm_ctx_ident(&c, encoded)) return false;
    const char *ok_str = (op_kind == SM_OP_INFIX) ? "oi" : (op_kind == SM_OP_PREFIX ? "op" : "oP");
    if (!sm_ctx_raw(&c, ok_str)) return false;
    if (fn->nparams > 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    }
    if (!fn->ret_ty) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else {
        if (!sm_ctx_emit_type(&c, fn->ret_ty)) return false;
    }
    if (fn->nparams <= 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else if (fn->nparams == 1 && fn->params[0].type && fn->params[0].type->kind != SM_TY_TUPLE) {
        if (!sm_ctx_emit_type(&c, fn->params[0].type)) return false;
    } else {
        for (int i = 0; i < fn->nparams; i++) {
            if (!sm_ctx_emit_type(&c, fn->params[i].type)) return false;
            if (i == 0) {
                if (!sm_ctx_ch(&c, '_')) return false;
            }
        }
        if (!sm_ctx_ch(&c, 't')) return false;
    }
    if (fn->ngen_params > 0 || fn->ngen_reqs > 0) {
        if (!sm_emit_gen_reqs(&c, fn->ngen_params, fn->gen_reqs, fn->ngen_reqs)) return false;
    }
    if (fn->is_async && !sm_ctx_raw(&c, "Ya")) return false;
    if (fn->error_ty) {
        if (!sm_ctx_emit_type(&c, fn->error_ty)) return false;
        if (!sm_ctx_raw(&c, "YK")) return false;
    } else if (fn->is_throws && !sm_ctx_ch(&c, 'K')) {
        return false;
    }
    if (!sm_ctx_ch(&c, 'F')) return false;
    if (fn->is_static && !sm_ctx_ch(&c, 'Z')) return false;
    return c.ok;
}

static inline bool sm_append_suffix_index(char *buf, size_t cap, const char *prefix, int idx) {
    size_t pos = strlen(buf);
    if (!sm_raw(buf, cap, &pos, prefix)) return false;
    return sm_emit_index(buf, cap, &pos, idx);
}

static inline bool sm_mangle_default_arg_gen(char *buf, size_t cap, const SmFuncSpec *fn, int param_index) {
    if (param_index < 0) return false;
    if (!sm_mangle_func(buf, cap, fn)) return false;
    return sm_append_suffix_index(buf, cap, "fA", param_index);
}

static inline bool sm_mangle_init_default_arg_gen(char *buf, size_t cap, const SmAccessorSpec *acc, int param_index) {
    if (!acc || param_index < 0) return false;
    SmAccessorSpec tmp = *acc;
    tmp.kind = SM_ACC_INIT_IMPL;
    if (!sm_mangle_accessor(buf, cap, &tmp)) return false;
    return sm_append_suffix_index(buf, cap, "fA", param_index);
}

static inline bool sm_mangle_protocol_desc(char *buf, size_t cap, const char *mod,
                                           const char *proto_name, const char *suffix) {
    if (!mod || !proto_name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    SmNominalSeg seg = { proto_name, 'P' };
    if (!sm_ctx_emit_nominal_path(&c, mod, &seg, 1)) return false;
    if (suffix && *suffix) {
        if (!sm_ctx_raw(&c, suffix)) return false;
    }
    return c.ok;
}

static inline bool sm_mangle_assoc_type_desc(char *buf, size_t cap, const char *assoc_name,
                                             const char *proto_mod, const char *proto_name) {
    if (!assoc_name || !proto_mod || !proto_name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, proto_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_ident(&c, assoc_name)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, true)) return false;
    return sm_ctx_raw(&c, "Tl");
}

static inline bool sm_mangle_base_proto_desc(char *buf, size_t cap, const char *mod,
                                             const char *proto_name, const char *base_mod,
                                             const char *base_name) {
    if (!mod || !proto_name || !base_mod || !base_name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_protocol(&c, mod, proto_name, true)) return false;
    if (!sm_ctx_emit_protocol(&c, base_mod, base_name, false)) return false;
    return sm_ctx_raw(&c, "Tb");
}

static inline bool sm_mangle_conformance_sym(char *buf, size_t cap, const char *conf_mod,
                                             const SmNominalSeg *conformer, int nconformer,
                                             const char *proto_mod, const char *proto_name,
                                             const char *suffix, bool is_lazy_accessor) {
    if (!conf_mod || !conformer || nconformer <= 0 || !proto_mod || !proto_name || !suffix) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, conf_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_nominal_path(&c, conf_mod, conformer, nconformer)) return false;
    if (is_lazy_accessor) {
        if (!sm_ctx_emit_nominal_path(&c, conf_mod, conformer, nconformer)) return false;
    }
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, false)) return false;
    if (!sm_ctx_module(&c, conf_mod)) return false;
    return sm_ctx_raw(&c, suffix);
}

static inline bool sm_mangle_base_conf_getter(char *buf, size_t cap, const char *conf_mod,
                                              const SmNominalSeg *conformer, int nconformer,
                                              const char *proto_mod, const char *proto_name,
                                              const char *base_mod, const char *base_name) {
    if (!conf_mod || !conformer || nconformer <= 0 || !proto_mod || !proto_name || !base_mod || !base_name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, conf_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_nominal_path(&c, conf_mod, conformer, nconformer)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, false)) return false;
    if (!sm_ctx_module(&c, conf_mod)) return false;
    if (!sm_ctx_emit_protocol(&c, base_mod, base_name, false)) return false;
    return sm_ctx_raw(&c, "Wb");
}

static inline bool sm_mangle_protocol_witness_thunk(char *buf, size_t cap,
                                                    const char *conf_mod,
                                                    const SmNominalSeg *conformer, int nconformer,
                                                    const char *proto_mod, const char *proto_name,
                                                    const SmFuncSpec *req_fn, bool is_prop_getter) {
    if (!conf_mod || !conformer || nconformer <= 0 || !proto_mod || !proto_name || !req_fn || !req_fn->name) {
        return false;
    }
    SmCtx c;
    sm_ctx_init(&c, buf, cap, conf_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_nominal_path(&c, conf_mod, conformer, nconformer)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, false)) return false;
    if (!sm_ctx_module(&c, conf_mod)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, true)) return false;
    if (!sm_ctx_ident(&c, req_fn->name)) return false;
    if (is_prop_getter) {
        if (req_fn->ret_ty && !sm_ctx_emit_type(&c, req_fn->ret_ty)) return false;
        return sm_ctx_raw(&c, "vgTW");
    }
    if (req_fn->nparams > 0) {
        bool any_label = false;
        for (int i = 0; i < req_fn->nparams; i++) {
            if (req_fn->params[i].label && req_fn->params[i].label[0]) { any_label = true; break; }
        }
        if (!any_label) {
            if (!sm_ctx_ch(&c, 'y')) return false;
        } else {
            for (int i = 0; i < req_fn->nparams; i++) {
                if (req_fn->params[i].label && req_fn->params[i].label[0]) {
                    if (!sm_ctx_ident(&c, req_fn->params[i].label)) return false;
                } else {
                    if (!sm_ctx_ch(&c, '_')) return false;
                }
            }
        }
    }
    if (!req_fn->ret_ty) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else {
        if (!sm_ctx_emit_type(&c, req_fn->ret_ty)) return false;
    }
    if (req_fn->nparams <= 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else if (req_fn->nparams == 1 && req_fn->params[0].type &&
               req_fn->params[0].type->kind != SM_TY_TUPLE &&
               !(req_fn->params[0].label && req_fn->params[0].label[0])) {
        if (!sm_ctx_emit_type(&c, req_fn->params[0].type)) return false;
    } else {
        for (int i = 0; i < req_fn->nparams; i++) {
            if (!sm_ctx_emit_type(&c, req_fn->params[i].type)) return false;
            if (i == 0) {
                if (!sm_ctx_ch(&c, '_')) return false;
            }
        }
        if (!sm_ctx_ch(&c, 't')) return false;
    }
    if (req_fn->is_async && !sm_ctx_raw(&c, "Ya")) return false;
    if (req_fn->error_ty) {
        if (!sm_ctx_emit_type(&c, req_fn->error_ty)) return false;
        if (!sm_ctx_raw(&c, "YK")) return false;
    } else if (req_fn->is_throws && !sm_ctx_ch(&c, 'K')) {
        return false;
    }
    if (!sm_ctx_ch(&c, 'F')) return false;
    if (req_fn->is_static && !sm_ctx_ch(&c, 'Z')) return false;
    return sm_ctx_raw(&c, "TW");
}

static inline bool sm_mangle_protocol_witness_op_thunk(char *buf, size_t cap,
                                                       const char *conf_mod,
                                                       const SmNominalSeg *conformer, int nconformer,
                                                       const char *proto_mod, const char *proto_name,
                                                       const char *op, SmOperatorKind op_kind,
                                                       const SmFuncSpec *req_fn) {
    if (!conf_mod || !conformer || nconformer <= 0 || !proto_mod || !proto_name || !op || !req_fn) return false;
    char encoded[64];
    if (!sm_mangle_operator_name(encoded, sizeof(encoded), op)) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, conf_mod);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (!sm_ctx_emit_nominal_path(&c, conf_mod, conformer, nconformer)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, false)) return false;
    if (!sm_ctx_module(&c, conf_mod)) return false;
    if (!sm_ctx_emit_protocol(&c, proto_mod, proto_name, true)) return false;
    if (!sm_ctx_ident(&c, encoded)) return false;
    const char *ok_str = (op_kind == SM_OP_INFIX) ? "oi" : (op_kind == SM_OP_PREFIX ? "op" : "oP");
    if (!sm_ctx_raw(&c, ok_str)) return false;
    if (req_fn->nparams > 0 && !sm_ctx_ch(&c, 'y')) return false;
    if (!req_fn->ret_ty) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else {
        if (!sm_ctx_emit_type(&c, req_fn->ret_ty)) return false;
    }
    if (req_fn->nparams <= 0) {
        if (!sm_ctx_ch(&c, 'y')) return false;
    } else if (req_fn->nparams == 1 && req_fn->params[0].type && req_fn->params[0].type->kind != SM_TY_TUPLE) {
        if (!sm_ctx_emit_type(&c, req_fn->params[0].type)) return false;
    } else {
        for (int i = 0; i < req_fn->nparams; i++) {
            if (!sm_ctx_emit_type(&c, req_fn->params[i].type)) return false;
            if (i == 0 && !sm_ctx_ch(&c, '_')) return false;
        }
        if (!sm_ctx_ch(&c, 't')) return false;
    }
    if (!sm_ctx_ch(&c, 'F')) return false;
    if (req_fn->is_static && !sm_ctx_ch(&c, 'Z')) return false;
    return sm_ctx_raw(&c, "TW");
}

static inline bool sm_mangle_opaque_desc(char *buf, size_t cap, const SmFuncSpec *fn) {
    if (!sm_mangle_func(buf, cap, fn)) return false;
    size_t pos = strlen(buf);
    return sm_raw(buf, cap, &pos, "QOMQ");
}

static inline bool sm_mangle_opaque_prop_desc(char *buf, size_t cap, const SmAccessorSpec *acc) {
    if (!acc || !acc->module || !acc->name) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, acc->module);
    if (!sm_ctx_raw(&c, "_$s")) return false;
    if (acc->owner && acc->nowner > 0) {
        if (!sm_ctx_emit_nominal_path(&c, acc->module, acc->owner, acc->nowner)) return false;
    } else {
        if (!sm_ctx_module(&c, acc->module)) return false;
    }
    if (!sm_ctx_ident(&c, acc->name)) return false;
    if (!sm_ctx_raw(&c, "QrvpQOMQ")) return false;
    return c.ok;
}

static inline bool sm_mangle_async_tu(char *buf, size_t cap, const SmFuncSpec *fn) {
    if (!fn || !fn->is_async) return false;
    if (!sm_mangle_func(buf, cap, fn)) return false;
    size_t pos = strlen(buf);
    return sm_raw(buf, cap, &pos, "Tu");
}

static inline bool sm_mangle_async_resume(char *buf, size_t cap, const SmFuncSpec *fn, int resume_idx) {
    if (!fn || !fn->is_async || resume_idx < 0) return false;
    if (!sm_mangle_func(buf, cap, fn)) return false;
    size_t pos = strlen(buf);
    int w = snprintf(buf + pos, cap - pos, "TY%d_", resume_idx);
    return w > 0 && pos + (size_t)w < cap;
}

static inline bool sm_mangle_curry_thunk(char *buf, size_t cap, const SmFuncSpec *enclosing_fn,
                                         const SmType *closure_ty, int cfu_idx, bool partial_apply) {
    if (!enclosing_fn || !closure_ty || cfu_idx < 0) return false;
    SmCtx c;
    sm_ctx_init(&c, buf, cap, enclosing_fn->module);
    if (!sm_mangle_func(buf, cap, enclosing_fn)) return false;
    size_t pos = strlen(buf);
    /* Emit the closure signature without its trailing 'c' since 'cfu' supplies it. */
    SmCtx cc;
    sm_ctx_init(&cc, buf + pos, cap - pos, enclosing_fn->module);
    if (!sm_ctx_emit_type(&cc, closure_ty)) return false;
    pos += cc.pos;
    if (closure_ty->kind == SM_TY_CLOSURE && closure_ty->fn_escaping && pos > 0 && buf[pos - 1] == 'c') {
        pos--;
    }
    buf[pos] = '\0';
    if (!sm_raw(buf, cap, &pos, "cfu")) return false;
    if (!sm_emit_index(buf, cap, &pos, cfu_idx)) return false;
    if (partial_apply && !sm_raw(buf, cap, &pos, "TA")) return false;
    return true;
}

#endif

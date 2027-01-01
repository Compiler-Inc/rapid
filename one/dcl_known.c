/* dcl_known.c: declarations that the language refers to, and what the linker needs to know about a declaration. */
#include "dcl_in.h"
#include "sdk_image.h"

#include <string.h>

/* ---- dcl_known ---- */

typedef struct Known { const char *module, *type, *name, *type_text; } Known;

static const Known known_table[DCL_K_COUNT] = {
#define X(id, module, name) [DCL_K_##id] = {module, name, NULL, NULL},
    DCL_KNOWN_TYPES(X)
#undef X
#define X(id, module, type, full_name, type_text) [DCL_K_##id] = {module, type, full_name, type_text},
    DCL_KNOWN_MEMBERS(X)
#undef X
};

const Dcl *dcl_known(OneCx *cx, DclKnown which) {
    DclTable *t = dcl_table(cx);
    if (t->known[which] || t->known_missing[which]) return t->known[which];
    const Known *k = &known_table[which];
    t->known[which] = k->name ? dcl_find(cx, k->module, k->type, k->name, k->type_text) : dcl_find_type(cx, k->module, k->type);
    t->known_missing[which] = !t->known[which] && !cx->module->opening;      /* no more modules will come */
    return t->known[which];
}

/* ---- @_semantics ---- */

bool dcl_semantics(OneCx *cx, const Dcl *d, const StrView **out, uint32_t *count) {
    *out = NULL;
    *count = 0;
    if (dcl_from_image(d)) {
        const DclImageOps *ops = DCL_OPS(d);
        if (ops->semantics) return ops->semantics(cx, DCL_OPS_CTX(d), d, out, count);
        if (!d->ast && !d->acc_ast) return false;       /* else its tree has the attributes, as in source */
    }
    const AstAttrList attrs = dcl_attrs(d);
    ONE_VEC(StrView) texts = {0};
    for (uint32_t i = 0; i < attrs.count; i++) {
        if (!sv_eq_cstr(attrs.items[i].name, "@_semantics")) continue;
        const StrView args = attrs.items[i].raw_args;
        const char *first = args.len ? memchr(args.ptr, '"', args.len) : NULL;
        const size_t rest = first ? args.len - (size_t)(first + 1 - args.ptr) : 0;
        const char *last = first ? memchr(first + 1, '"', rest) : NULL;
        if (!last) return dcl_unknown(cx, d, "@_semantics without a text");
        *ONE_PUSH(dcl_table(cx)->arena, &texts) = sv_make(first + 1, (uint32_t)(last - first - 1));
    }
    *out = texts.items;
    *count = texts.count;
    return true;
}

/* ---- MD5 (RFC 1321): the names of private declarations need it ---- */

static uint32_t rotate(uint32_t v, unsigned by) {
    return v << by | v >> (32 - by);
}

static void md5_block(uint32_t state[4], const uint8_t block[64]) {
    static const uint8_t shifts[4][4] = {{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}};
    static const uint32_t sines[64] = {
        0xd76aa478, 0xe8c7b756, 0x242070db, 0xc1bdceee, 0xf57c0faf, 0x4787c62a, 0xa8304613, 0xfd469501,
        0x698098d8, 0x8b44f7af, 0xffff5bb1, 0x895cd7be, 0x6b901122, 0xfd987193, 0xa679438e, 0x49b40821,
        0xf61e2562, 0xc040b340, 0x265e5a51, 0xe9b6c7aa, 0xd62f105d, 0x02441453, 0xd8a1e681, 0xe7d3fbc8,
        0x21e1cde6, 0xc33707d6, 0xf4d50d87, 0x455a14ed, 0xa9e3e905, 0xfcefa3f8, 0x676f02d9, 0x8d2a4c8a,
        0xfffa3942, 0x8771f681, 0x6d9d6122, 0xfde5380c, 0xa4beea44, 0x4bdecfa9, 0xf6bb4b60, 0xbebfbc70,
        0x289b7ec6, 0xeaa127fa, 0xd4ef3085, 0x04881d05, 0xd9d4d039, 0xe6db99e5, 0x1fa27cf8, 0xc4ac5665,
        0xf4292244, 0x432aff97, 0xab9423a7, 0xfc93a039, 0x655b59c3, 0x8f0ccc92, 0xffeff47d, 0x85845dd1,
        0x6fa87e4f, 0xfe2ce6e0, 0xa3014314, 0x4e0811a1, 0xf7537e82, 0xbd3af235, 0x2ad7d2bb, 0xeb86d391,
    };
    uint32_t words[16], a = state[0], b = state[1], c = state[2], d = state[3];
    for (unsigned i = 0; i < 16; i++) {
        words[i] = (uint32_t)block[i * 4] | (uint32_t)block[i * 4 + 1] << 8 | (uint32_t)block[i * 4 + 2] << 16 |
                   (uint32_t)block[i * 4 + 3] << 24;
    }
    for (unsigned i = 0; i < 64; i++) {
        uint32_t mix;
        unsigned at;
        switch (i / 16) {
            case 0: mix = (b & c) | (~b & d); at = i; break;
            case 1: mix = (d & b) | (~d & c); at = (5 * i + 1) % 16; break;
            case 2: mix = b ^ c ^ d; at = (3 * i + 5) % 16; break;
            default: mix = c ^ (b | ~d); at = 7 * i % 16; break;
        }
        const uint32_t next = b + rotate(a + mix + sines[i] + words[at], shifts[i / 16][i % 4]);
        a = d;
        d = c;
        c = b;
        b = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

static void md5(const char *text, size_t length, uint8_t out[16]) {
    uint32_t state[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    uint8_t block[64];
    size_t at = 0;
    for (; length - at >= 64; at += 64) {
        memcpy(block, text + at, 64);
        md5_block(state, block);
    }
    const size_t rest = length - at;
    memset(block, 0, sizeof block);
    memcpy(block, text + at, rest);
    block[rest] = 0x80;
    if (rest >= 56) {
        md5_block(state, block);
        memset(block, 0, sizeof block);
    }
    const uint64_t bits = (uint64_t)length * 8;
    for (unsigned i = 0; i < 8; i++) block[56 + i] = (uint8_t)(bits >> (8 * i));
    md5_block(state, block);
    for (unsigned i = 0; i < 16; i++) out[i] = (uint8_t)(state[i / 4] >> (8 * (i % 4)));
}

/* ---- Private and local names ---- */

/* "_" and the MD5 of module name and file name, in capitals. */
static const char *file_discriminator(OneCx *cx, DclFile *file) {
    if (file->discriminator) return file->discriminator;
    if (file->mod->image || file->index >= cx->module->file_count) return NULL;
    const char *path = cx->module->files[file->index].path;
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    uint8_t sum[16];
    const char *text = one_printf(cx->arena, "%.*s%s", (int)file->mod->name.len, file->mod->name.ptr, slash ? slash + 1 : path);
    md5(text, strlen(text), sum);
    char *out = one_alloc(dcl_table(cx)->arena, 34);
    out[0] = '_';
    for (unsigned i = 0; i < 32; i++) out[i + 1] = "0123456789ABCDEF"[sum[i / 2] >> (i % 2 ? 0 : 4) & 15];
    file->discriminator = out;
    return out;
}

/* Only the outermost private declaration has one. */
static bool carries_discriminator(const Dcl *d) {
    if (d->kind == DCL_EXTENSION || d->kind == DCL_MODULE || dcl_rec(d)->local) return false;
    if (dcl_rec(d)->formal > DCL_FILEPRIVATE) return false;
    for (const Dcl *p = d->parent; p && p->kind != DCL_MODULE; p = p->parent) {
        if (p->kind == DCL_EXTENSION) p = dcl_rec(p)->body->nominal;
        if (!p) return false;
        if (dcl_rec(p)->local || dcl_rec(p)->formal <= DCL_FILEPRIVATE) return false;
    }
    return true;
}

const char *dcl_discriminator(OneCx *cx, const Dcl *d) {
    dcl_settle(cx);
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    if (dcl_from_image(d) || !dcl_rec(d)->in || !carries_discriminator(d)) return NULL;
    return file_discriminator(cx, dcl_rec(d)->in);
}

const char *dcl_file_discriminator(OneCx *cx, uint32_t file) {
    DclFile *in = dcl_file_of(cx, file);
    return in ? file_discriminator(cx, in) : NULL;
}

static const DclLocal *local_of(OneCx *cx, const Dcl *d) {
    if (!dcl_rec(d)->local || !d->ast) return NULL;
    return dcl_local_of(dcl_locals(cx, d->parent, dcl_rec(d)->in), d->name, d->ast, d->sub);
}

uint32_t dcl_local_index(OneCx *cx, const Dcl *d) {
    const DclLocal *l = local_of(cx, d->kind == DCL_ACCESSOR ? d->parent : d);
    return l ? l->number : 0;
}

void dcl_set_body_around(const Dcl *d, const struct TtBody *body) {
    if (dcl_is_in_code(d)) dcl_rec(d)->around = body;
}

bool dcl_body_around(OneCx *cx, const Dcl *d, const struct TtBody **body) {
    if (d->kind == DCL_ACCESSOR) d = d->parent;
    *body = dcl_rec(d)->around;
    if (*body) return true;
    const DclLocal *l = local_of(cx, d);
    return !l || !l->closure;
}

void dcl_set_local_body(const Dcl *func, const struct TtBody *body) {
    if (dcl_is_in_code(func)) dcl_rec(func)->built = body;
}

const struct TtBody *dcl_local_body(const Dcl *func) { return dcl_rec(func)->built; }

/* ---- Reaching it ---- */

/* V of `@backDeployed(before: iOS V)` as major<<16 | minor<<8 | patch; 0: not written, or for other systems only. */
static uint32_t back_deployed_before(const OneCx *cx, const Dcl *d) {
    const AstAttr *a = dcl_get_attr(dcl_attrs(d), "@backDeployed");
    return a ? dcl_version_in(cx, a->raw_args) : 0;
}

uint32_t dcl_back_deployed(OneCx *cx, const Dcl *func) {
    if (func->kind == DCL_ACCESSOR) func = func->parent;
    if (!dcl_from_image(func)) return back_deployed_before(cx, func);
    const DclImageOps *ops = DCL_OPS(func);
    return ops->back_deployed ? ops->back_deployed(cx, DCL_OPS_CTX(func), func) : 0;
}

/* The text of a plain string literal, `"Name"`. Empty: something else. */
static StrView plain_string(const AstExpr *e) {
    const StrView raw = e && e->kind == EXPR_STRING ? e->as.lit : sv_empty();
    if (raw.len < 2 || raw.ptr[0] != '"' || raw.ptr[raw.len - 1] != '"') return sv_empty();
    const StrView text = sv_make(raw.ptr + 1, raw.len - 2);
    return memchr(text.ptr, '\\', text.len) || memchr(text.ptr, '"', text.len) ? sv_empty() : text;
}

/* `= #externalMacro(module: "Module", type: "Type")` */
const char *dcl_macro_impl(OneCx *cx, const Dcl *macro) {
    const AstExpr *e = macro->kind == DCL_MACRO && macro->ast ? macro->ast->as.macro_decl.init : NULL;
    if (!e || e->kind != EXPR_POUND_EXPR || !sv_eq_cstr(e->as.pound.name, "#externalMacro") || e->as.pound.arg_count != 2) return NULL;
    const AstCallArg *args = e->as.pound.args;
    if (!sv_eq_cstr(args[0].label, "module") || !sv_eq_cstr(args[1].label, "type")) return NULL;
    const StrView module = plain_string(args[0].value), type = plain_string(args[1].value);
    if (!module.len || !type.len) return NULL;
    return one_printf(cx->arena, "%.*s.%.*s", (int)module.len, module.ptr, (int)type.len, type.ptr);
}

/* What contains `d` can take away its symbol too. */
static DclReach reach_in_library(OneCx *cx, const Dcl *d) {
    DclReach reach = DCL_EXTERNAL;
    if (d->kind == DCL_MACRO) return DCL_NOWHERE;
    if (d->flags & DCL_F_DYNAMIC) return DCL_OBJC;
    const Ty *up = NULL;                 /* a root class with @objc: only Objective-C has these, as in sym_bridge.c */
    if (d->kind == DCL_CLASS && (d->flags & DCL_F_OBJC) && dcl_superclass(cx, d, &up) && !up) return DCL_OBJC;
    for (; d && d->kind != DCL_MODULE; d = d->parent) {
        if (d->flags & DCL_F_UNAVAILABLE) return DCL_NOWHERE;
        if (dcl_has_attr(dcl_attrs(d), "@_alwaysEmitIntoClient")) reach = DCL_CLIENT;
        else if (reach == DCL_EXTERNAL && cx->options->min_os < back_deployed_before(cx, d)) reach = DCL_BACK_DEPLOY;
    }
    return reach;
}

static DclReach in_module(const OneCx *cx, const Dcl *d) {
    if (d->file == UINT32_MAX || cx->file == ONE_NO_FILE) return DCL_REACH_UNKNOWN;
    return d->file == cx->file ? DCL_HERE : DCL_SIBLING;
}

DclReach dcl_reach(OneCx *cx, const Dcl *d) {
    dcl_settle(cx);
    if (d->kind == DCL_INIT && (d->flags & DCL_F_IMPLICIT) && d->image_id == SDK_NONE && d->parent && dcl_from_image(d->parent)) {
        const struct SdkForeign *c = dcl_foreign(cx, d->parent);
        if (c && c->kind == SDK_FOREIGN_STRUCT) return DCL_CLIENT;
    }
    if (dcl_from_image(d)) {
        const DclImageOps *ops = DCL_OPS(d);
        return ops->reach ? ops->reach(cx, DCL_OPS_CTX(d), d) : DCL_REACH_UNKNOWN;
    }
    const DclMod *mod = dcl_rec(d)->mod;
    if (mod && mod->over) return mod->over->reach(cx, mod->over_ctx, d);
    if (d->image) return reach_in_library(cx, d);
    if (d->kind == DCL_MACRO) return DCL_NOWHERE;
    if ((d->flags & DCL_F_DYNAMIC) && d->kind != DCL_INIT) return DCL_OBJC;      /* Swift calls the allocating init */
    return in_module(cx, d);
}

DclReach dcl_home(OneCx *cx, const Dcl *d) {
    const DclReach reach = dcl_reach(cx, d);
    const DclMod *mod = dcl_rec(d)->mod;
    return reach != DCL_OBJC || d->image || (mod && mod->over) ? reach : in_module(cx, d);
}

bool dcl_built_here(const Dcl *d) {
    const DclMod *mod = dcl_rec(d)->mod;
    return mod && mod->built_here && !mod->over;
}

bool dcl_from_header(const Dcl *d) {
    const DclMod *mod = dcl_rec(d)->mod;
    return mod && mod->over != NULL;
}

bool dcl_has_resilient_metadata(OneCx *cx, const Dcl *d) {
    if (!d || (d->kind != DCL_CLASS && d->kind != DCL_ACTOR)) return false;
    if (d->flags & DCL_F_RESILIENT) return true;
    const DclMod *mod = dcl_rec(d)->mod;
    return mod && mod->evolution && !dcl_foreign(cx, d) && !dcl_is_known(cx, d, DCL_K_NSOBJECT) && dcl_is_exported(d);
}

bool dcl_shares_defaults(OneCx *cx, const Dcl *func) {
    const DclReach home = dcl_home(cx, func);
    return home == DCL_EXTERNAL || home == DCL_CLIENT || home == DCL_BACK_DEPLOY ||
           (home == DCL_OBJC && func->image && !dcl_foreign(cx, func));
}

const struct SdkForeign *dcl_foreign(OneCx *cx, const Dcl *d) {
    const DclMod *mod = dcl_rec(d)->mod;
    if (mod && mod->over) return mod->over->foreign(cx, mod->over_ctx, d);
    if (!dcl_from_image(d) || !DCL_OPS(d)->foreign) return NULL;
    return DCL_OPS(d)->foreign(cx, DCL_OPS_CTX(d), d);
}

uint32_t dcl_introduced(OneCx *cx, const Dcl *d) {
    if (!dcl_from_image(d)) return d->ast ? dcl_stated_version(cx, d) : 0;
    if (!DCL_OPS(d)->introduced) return 0;
    return DCL_OPS(d)->introduced(cx, DCL_OPS_CTX(d), d);
}

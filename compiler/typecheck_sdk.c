#define _POSIX_C_SOURCE 200809L

#include "typecheck_image.h"

/* SDK tables: names, types, members and conformances. */

static uint64_t name_hash(const char *p, size_t n) {
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < n; ++i) h = (h ^ (unsigned char)p[i]) * UINT64_C(1099511628211);
    return h ? h : 1u;
}

static void sdk_name_add(TcContext *ctx, const char *p, size_t n) {
    uint64_t h = name_hash(p, n);
    uint32_t i = (uint32_t)h & (ctx->sdk_name_cap - 1u);
    while (ctx->sdk_names[i] && ctx->sdk_names[i] != h) i = (i + 1u) & (ctx->sdk_name_cap - 1u);
    ctx->sdk_names[i] = h;
}

/* The importer drops words from the end of a selector piece when they
 * repeat its type, so every capitalised prefix can be the Swift name. */
static void sdk_selector_add(TcContext *ctx, const char *name) {
    size_t n = strcspn(name, ":");
    for (size_t i = 1; i <= n; ++i)
        if (i == n || (isupper((unsigned char)name[i]) && !isupper((unsigned char)name[i - 1])))
            sdk_name_add(ctx, name, i);
}

/* Whether any imported library declares something with this name. The set
 * is built only when a lookup has already failed. */
bool tc_sdk_declares_name(TcContext *ctx, StrView name) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2) return false;
    if (!ctx->sdk_names) {
        const SdkV2Header *h = v2->hdr;
        uint64_t want = (uint64_t)h->ntypes + h->nmembers + h->nfuncs + h->nobjc_props +
                        (uint64_t)h->nobjc_sels * 4u;
        ctx->sdk_name_cap = 1024u;
        while (ctx->sdk_name_cap < want * 2u) ctx->sdk_name_cap *= 2u;
        ctx->sdk_names = calloc(ctx->sdk_name_cap, sizeof(*ctx->sdk_names));
        if (!ctx->sdk_names) abort();
        const char *n;
        for (uint32_t i = 0; i < h->ntypes; ++i)
            n = sdk_v2_str(v2, v2->types[i].name_off), sdk_name_add(ctx, n, strlen(n));
        for (uint32_t i = 0; i < h->nmembers; ++i)
            n = sdk_v2_str(v2, v2->members[i].name_off), sdk_name_add(ctx, n, strlen(n));
        for (uint32_t i = 0; i < h->nfuncs; ++i)
            n = sdk_v2_str(v2, v2->funcs[i].name_off), sdk_name_add(ctx, n, strlen(n));
        for (uint32_t i = 0; i < h->nobjc_props; ++i)
            sdk_selector_add(ctx, sdk_v2_str(v2, v2->objc_props[i].name_off));
        for (uint32_t i = 0; i < h->nobjc_sels; ++i)
            sdk_selector_add(ctx, sdk_v2_str(v2, v2->objc_sels[i].name_off));
    }
    uint64_t hash = name_hash(name.ptr, name.len);
    for (uint32_t i = (uint32_t)hash & (ctx->sdk_name_cap - 1u); ctx->sdk_names[i];
         i = (i + 1u) & (ctx->sdk_name_cap - 1u))
        if (ctx->sdk_names[i] == hash) return true;
    return false;
}

#define TC_TYPE_FILTER_BITS (1u << 20)

static void note_type_name(TcContext *ctx, const char *full) {
    const char *dot = strrchr(full, '.'), *last = dot ? dot + 1 : full;
    uint64_t bit = (name_hash(last, strlen(last)) >> 7) % TC_TYPE_FILTER_BITS;
    ctx->sdk_type_filter[bit >> 3] |= (uint8_t)(1u << (bit & 7u));
}

/* False if no library type has this last name component. Most names that are looked up as types
 * are not, and a search visits every imported module and what it exports again. */
static bool may_be_sdk_type(TcContext *ctx, StrView name) {
    if (!ctx->sdk_type_filter) {
        /* Reading all names pays only in a program that asks often. */
        if (++ctx->sdk_type_asked < 2000u) return true;
        ctx->sdk_type_filter = calloc(TC_TYPE_FILTER_BITS / 8u, 1);
        if (!ctx->sdk_type_filter) abort();
        const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
        const SdkSwift *sdk = ctx->opts.sdk;
        for (uint32_t i = 0; v2 && i < v2->hdr->ntypes; ++i) note_type_name(ctx, sdk_v2_str(v2, v2->types[i].full_name_off));
        for (uint32_t i = 0; sdk && i < sdk->hdr->ntypes; ++i) note_type_name(ctx, sdk_str(sdk, sdk->types[i].full_name_off));
    }
    name = tc_last_name(name);
    uint64_t bit = (name_hash(name.ptr, name.len) >> 7) % TC_TYPE_FILTER_BITS;
    return (ctx->sdk_type_filter[bit >> 3] >> (bit & 7u)) & 1u;
}

/* The same answer as tc_sdk_declares_name, or true while asking is cheaper than reading all names. */
bool tc_sdk_may_declare(TcContext *ctx, StrView name) {
    if (!ctx->sdk_names && ++ctx->sdk_names_asked < 10000u) return true;
    return tc_sdk_declares_name(ctx, name);
}

/* C declarations are not in the interface table. They are recognisable
 * by the naming conventions of C and of prefixed frameworks. */
static bool looks_like_c_name(StrView name) {
    bool upper = false, lower = false;
    for (uint32_t i = 0; i < name.len; ++i) {
        if (isupper((unsigned char)name.ptr[i])) upper = true;
        else if (islower((unsigned char)name.ptr[i])) lower = true;
    }
    if (!upper || !lower) return true;
    /* The runtime spells class_getName and method_setImplementation. */
    if (islower((unsigned char)name.ptr[0]) && memchr(name.ptr, '_', name.len)) return true;
    return name.len > 2 && isupper((unsigned char)name.ptr[1]) &&
           (isupper((unsigned char)name.ptr[0]) || name.ptr[0] == 'k');
}

/* A module other than Swift was imported and its contents are not fully
 * described by the table or a loaded module. */
static bool imports_c_module(const TcContext *ctx) {
    if (ctx->opts.sdk_v2)
        for (uint32_t i = 0; i < ctx->import_count; ++i)
            if (ctx->imports[i].len && ctx->imports[i].ptr[0] != '_' &&
                !sv_eq_cstr(ctx->imports[i], "Swift")) return true;
    return false;
}

/* Whether the contents of a module are known: it is in the library table or loaded, and so is
 * every module that it hands on. */
static bool is_read(TcContext *ctx, StrView name) {
    char module[128];
    for (uint32_t k = 0; k < name.len; ++k)
        if (name.ptr[k] == '.') name.len = k; /* a submodule */
    if (!name.len || sv_eq_cstr(name, "Swift")) return true;
    TcModule *m = tc_source_module(ctx, name);
    if (m) {
        if (m->read) return m->read == 1;
        m->read = 1;
        for (uint32_t i = 0; m->read == 1 && i < m->import_count; ++i)
            if (m->exports[i] && !is_read(ctx, m->imports[i])) m->read = 2;
        return m->read == 1;
    }
    if (ctx->opts.image && sdk_find_module(ctx->opts.image, name) != SDK_NONE) return true;
    for (uint32_t r = 0; r < ctx->rmod_count; ++r)
        if (sv_eq_cstr(name, rmod_str(ctx->rmods[r], ctx->rmods[r]->hdr->mod_name_off))) return true;
    if (!ctx->opts.sdk_v2 || name.len >= sizeof(module)) return false;
    memcpy(module, name.ptr, name.len);
    module[name.len] = '\0';
    return sdk_v2_find_module(ctx->opts.sdk_v2, module, NULL);
}

/* Whether the contents of some imported module are not known, so that a failed lookup proves nothing. */
bool tc_unread_import(TcContext *ctx) {
    if (ctx->open_imports_count == tc_import_key(ctx) && ctx->open_imports_mods == ctx->rmod_count)
        return ctx->open_imports;
    ctx->open_imports_count = tc_import_key(ctx);
    ctx->open_imports_mods = ctx->rmod_count;
    ctx->open_imports = false;
    for (uint32_t i = 0; i < ctx->import_count && !ctx->open_imports; ++i)
        ctx->open_imports = !is_read(ctx, ctx->imports[i]);
    return ctx->open_imports;
}

static void sig_type_set_put(TcContext *ctx, StrView name) {
    if (!name.len || name.len >= 127u) return;
    if (ctx->sig_type_count * 2u >= ctx->sig_type_cap) {
        uint32_t ncap = ctx->sig_type_cap ? ctx->sig_type_cap * 2u : 4096u;
        StrView *nt = calloc(ncap, sizeof(*nt));
        if (!nt) abort();
        uint32_t mask = ncap - 1u;
        for (uint32_t i = 0; i < ctx->sig_type_cap; ++i) {
            if (!ctx->sig_type_names[i].len) continue;
            uint32_t idx = sv_hash(ctx->sig_type_names[i]) & mask;
            while (nt[idx].len) idx = (idx + 1u) & mask;
            nt[idx] = ctx->sig_type_names[i];
        }
        free(ctx->sig_type_names);
        ctx->sig_type_names = nt;
        ctx->sig_type_cap = ncap;
    }
    uint32_t mask = ctx->sig_type_cap - 1u;
    uint32_t idx = sv_hash(name) & mask;
    while (ctx->sig_type_names[idx].len) {
        if (sv_eq(ctx->sig_type_names[idx], name)) return;
        idx = (idx + 1u) & mask;
    }
    ctx->sig_type_names[idx] = name;
    ctx->sig_type_count++;
}

static void build_sig_type_set(TcContext *ctx, const SdkSwiftV2 *v2) {
    if (ctx->sig_type_cap || !v2->strtab || !v2->strtab_size) return;
    ctx->sig_type_cap = 4096u;
    ctx->sig_type_names = calloc(ctx->sig_type_cap, sizeof(*ctx->sig_type_names));
    if (!ctx->sig_type_names) abort();
    const char *end = v2->strtab + v2->strtab_size;
    /* Remember last checked module name to skip repeated sdk_v2_find_module calls. */
    char prev_mod[128] = {0};
    size_t prev_len = 0;
    bool prev_ok = false;
    for (const char *s = v2->strtab; s < end; s += strlen(s) + 1u) {
        for (const char *p = s; *p; ++p) {
            if (*p != '.') continue;
            if (!isupper((unsigned char)p[1])) continue;
            const char *start = p;
            while (start > s && (isalnum((unsigned char)start[-1]) || start[-1] == '_')) --start;
            if (start == p || (start > s && start[-1] == '.')) continue;
            const char *nend = p + 1;
            while (isalnum((unsigned char)*nend) || *nend == '_') ++nend;
            if (*nend == '.') continue;
            size_t mlen = (size_t)(p - start);
            if (!mlen || mlen >= sizeof(prev_mod)) continue;
            bool ok;
            if (mlen == prev_len && memcmp(prev_mod, start, mlen) == 0) {
                ok = prev_ok;
            } else {
                memcpy(prev_mod, start, mlen);
                prev_mod[mlen] = '\0';
                prev_len = mlen;
                ok = sdk_v2_find_module(v2, prev_mod, NULL);
                prev_ok = ok;
            }
            if (ok) sig_type_set_put(ctx, sv_make(p + 1, (uint32_t)(nend - (p + 1))));
        }
    }
}

/* A type from a header has no entry of its own, but the signatures that use
 * it spell it Module.Name. */
static bool signature_names_type(TcContext *ctx, StrView name) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || !v2->strtab || !v2->strtab_size || !name.len || name.len >= 127u || !isupper((unsigned char)name.ptr[0])) return false;
    build_sig_type_set(ctx, v2);
    uint32_t mask = ctx->sig_type_cap - 1u;
    uint32_t idx = sv_hash(name) & mask;
    for (;;) {
        StrView e = ctx->sig_type_names[idx];
        if (!e.len) return false;
        if (sv_eq(e, name)) return true;
        idx = (idx + 1u) & mask;
    }
}

/* Decide whether a failed unqualified lookup is a gap in our knowledge
 * or a name that nothing in scope declares. */
bool tc_name_may_be_imported(TcContext *ctx, StrView name) {
    if (tc_unread_import(ctx)) return true;
    char prefixed[128];
    if (ctx->opts.sdk_v2 && name.len + 3u < sizeof(prefixed) && name.len && imports_c_module(ctx)) {
        memcpy(prefixed, "NS", 2);
        memcpy(prefixed + 2, name.ptr, name.len);
        prefixed[name.len + 2u] = '\0';
        if (sdk_v2_find_objc_class(ctx->opts.sdk_v2, prefixed)) return true;
    }
    return tc_sdk_declares_name(ctx, name) || (imports_c_module(ctx) && looks_like_c_name(name)) ||
           (imports_c_module(ctx) && signature_names_type(ctx, name));
}

static void parse_sdk_generic_params(TcContext *ctx, const char *gp_str,
                                     TcGenParamInfo **out_gps, uint32_t *out_n) {
    *out_gps = NULL;
    *out_n = 0;
    if (!gp_str || gp_str[0] != '<') return;
    const char *p = gp_str + 1;
    TcGenParamInfo tmp[TC_MAX_GEN_PARAMS];
    uint32_t ng = 0;
    while (*p && *p != '>' && ng < TC_MAX_GEN_PARAMS) {
        while (*p == ' ' || *p == ',') p++;
        const char *s = p;
        while (*p && *p != ',' && *p != '>' && *p != ':') p++;
        StrView gn = tc_sv_trim(sv_make(s, (uint32_t)(p - s)));
        if (gn.len > 0) {
            tmp[ng] = (TcGenParamInfo){.name = arena_copy_sv(&ctx->arena, gn), .id = ctx->next_gen_id++};
            ng++;
        }
        while (*p && *p != ',' && *p != '>') p++;
    }
    if (ng > 0) {
        *out_gps = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, ng);
        memcpy(*out_gps, tmp, sizeof(TcGenParamInfo) * ng);
        *out_n = ng;
    }
}

/* The result of a library function ends with its where clause. Cut that off,
 * and keep the conformances it asks of the function's own parameters. */
static StrView split_result(TcContext *ctx, const char *text, TcGenParamInfo *gens, uint32_t n) {
    StrView ret = tc_sv_trim(sv_from_cstr(text ? text : "")), rest = {0};
    for (uint32_t i = 0; i + 7u < ret.len; ++i) {
        if (memcmp(ret.ptr + i, " where ", 7)) continue;
        rest = sv_make(ret.ptr + i + 7, ret.len - i - 7u);
        ret.len = i;
    }
    while (rest.len) {
        uint32_t end = 0, colon = 0;
        int depth = 0;
        for (; end < rest.len && (rest.ptr[end] != ',' || depth); ++end) {
            if (rest.ptr[end] == '<') ++depth;
            else if (rest.ptr[end] == '>') --depth;
            else if (rest.ptr[end] == ':' && !colon) colon = end;
        }
        StrView subject = tc_sv_trim(sv_make(rest.ptr, colon));
        StrView bound = tc_sv_trim(sv_make(rest.ptr + colon + 1u, colon ? end - colon - 1u : 0));
        bool plain = bound.len != 0;
        uint32_t start = 0;
        for (uint32_t i = 0; i < bound.len; ++i) {
            if (bound.ptr[i] == '.') start = i + 1u;
            else if (!isalnum((unsigned char)bound.ptr[i]) && bound.ptr[i] != '_') plain = false;
        }
        for (uint32_t i = 0; plain && i < n; ++i) {
            if (!sv_eq(gens[i].name, subject)) continue;
            AstType *t = ARENA_ALLOC_N(&ctx->arena, AstType, 1);
            memset(t, 0, sizeof(*t));
            t->kind = TYPE_NAMED;
            t->as.named.name.name = sv_make(bound.ptr + start, bound.len - start);
            if (gens[i].constraint) {
                AstType *both = ARENA_ALLOC_N(&ctx->arena, AstType, 1);
                memset(both, 0, sizeof(*both));
                both->kind = TYPE_COMPOSITION;
                both->as.comp.types = ARENA_ALLOC_N(&ctx->arena, AstType *, 2);
                both->as.comp.types[0] = (AstType *)gens[i].constraint;
                both->as.comp.types[1] = t;
                both->as.comp.type_count = 2;
                t = both;
            }
            gens[i].constraint = t;
        }
        rest = end < rest.len ? sv_make(rest.ptr + end + 1u, rest.len - end - 1u) : (StrView){0};
    }
    return ret;
}

void tc_parse_sdk_csv_inherits(TcContext *ctx, uint32_t td_idx, const char *csv) {
    if (!csv || !csv[0]) return;
    StrView tmp[32];
    uint32_t n = 0;
    const char *p = csv;
    while (*p && n < 32u) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        const char *s = p;
        int angle = 0;
        while (*p && !(*p == ',' && angle == 0)) {
            if (*p == '<') angle++;
            else if (*p == '>' && angle > 0) angle--;
            p++;
        }
        StrView item = tc_sv_trim(sv_make(s, (uint32_t)(p - s)));
        /* Strip generic args `<...>` */
        int lt = -1;
        for (uint32_t k = 0; k < item.len; k++) {
            if (item.ptr[k] == '<') { lt = (int)k; break; }
        }
        if (lt > 0) item = tc_sv_trim(sv_make(item.ptr, (uint32_t)lt));
        /* Take short name after last '.' */
        int dot = -1;
        for (int k = (int)item.len - 1; k >= 0; k--) {
            if (item.ptr[k] == '.') { dot = k; break; }
        }
        if (dot >= 0 && (uint32_t)(dot + 1) < item.len) {
            item = sv_make(item.ptr + dot + 1, item.len - (uint32_t)dot - 1);
        }
        if (item.len > 0) {
            bool dup = false;
            for (uint32_t k = 0; k < n; k++) {
                if (sv_eq(tmp[k], item)) { dup = true; break; }
            }
            if (!dup) tmp[n++] = arena_copy_sv(&ctx->arena, item);
        }
    }
    if (n > 0) {
        TcTypeDef *td = &ctx->typedefs[td_idx];
        td->inherits = ARENA_ALLOC_N(&ctx->arena, StrView, n);
        memcpy(td->inherits, tmp, sizeof(StrView) * n);
        td->inherit_count = n;
        ctx->type_epoch++;
    }
}

/* A type from a C header that the table knows by name only. It can be a
 * struct as well as another name for a number, so nothing is assumed. */
static bool only_a_name(const SdkSwiftV2 *v2, const SdkV2Type *st) {
    return st->kind == SDK_V2_TYPE_STRUCT && (st->flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) && !st->member_count &&
           st->objc_class_idx == SDK_V2_EMPTY_SLOT && !*sdk_v2_str(v2, st->conformances_off) &&
           !*sdk_v2_str(v2, st->underlying_type_off);
}

/* Whether a type can have initializers that only its C or Objective-C
 * header declares. A struct for which the table lists none of its own is
 * one: a C type that the library's Swift half merely extends. */
static bool headers_add_inits(const SdkSwiftV2 *v2, const SdkV2Type *st) {
    if (st->objc_class_idx != SDK_V2_EMPTY_SLOT) return true;
    /* An option set or enum of a header is made from its raw value. */
    if (st->flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) return true;
    if (st->kind != SDK_V2_TYPE_STRUCT) return false;
    /* A class that Swift renames, where the table lists only the additions. */
    char prefixed[128];
    int length = st->flags ? 0 : snprintf(prefixed, sizeof(prefixed), "NS%s", sdk_v2_str(v2, st->name_off));
    if (length > 0 && (size_t)length < sizeof(prefixed) && sdk_v2_find_objc_class(v2, prefixed)) return true;
    for (uint32_t i = 0; i < st->member_count; ++i)
        if (v2->members[st->member_start + i].kind == SDK_V2_MEMBER_INIT) return false;
    return true;
}

/* The table has no superclass for a class with type parameters. A mutable
 * collection inherits from the one it is named after. */
static const char *objc_superclass(TcContext *ctx, StrView name, const char *listed) {
    if ((listed && listed[0]) || !sv_starts_with_cstr(name, "NSMutable") || name.len == 9u) return listed;
    char *super = tc_arena_printf(&ctx->arena, "NS%.*s", (int)name.len - 9, name.ptr + 9);
    return sdk_v2_find_objc_class(ctx->opts.sdk_v2, super) ? super : listed;
}

static uint32_t sdk_v2_register_type_ptr(TcContext *ctx, const SdkV2Type *st) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || !st) return TC_NO_INDEX;
    uint32_t sdk_idx = (uint32_t)(st - v2->types);
    uint32_t known = tc_type_of_entry(ctx, TC_TABLE_SDK, sdk_idx);
    if (known != TC_NO_INDEX) return known;

    StrView short_name = sv_from_cstr(sdk_v2_str(v2, st->name_off));
    if (st->parent_type_idx != SDK_V2_EMPTY_SLOT)
        short_name = sv_from_cstr(sdk_v2_str(v2, st->full_name_off));
    uint32_t existing = tc_find_typedef_idx(ctx, short_name);
    if (existing != TC_NO_INDEX && !ctx->typedefs[existing].is_from_sdk &&
        ctx->typedefs[existing].is_builtin) {
        return existing;
    }

    TcNomKind nk = TC_NOM_STRUCT;
    if (st->kind == SDK_V2_TYPE_CLASS) nk = TC_NOM_CLASS;
    else if (st->kind == SDK_V2_TYPE_ENUM) nk = TC_NOM_ENUM;
    else if (st->kind == SDK_V2_TYPE_PROTOCOL) nk = TC_NOM_PROTOCOL;
    else if (st->kind == SDK_V2_TYPE_ACTOR) nk = TC_NOM_ACTOR;
    else if (st->kind == SDK_V2_TYPE_TYPEALIAS) nk = TC_NOM_TYPEALIAS;
    bool unknown = only_a_name(v2, st);
    if (unknown) nk = TC_NOM_TYPEALIAS;
    /* NSObject collides with protocol NSObject in RSWK2; treat as a class. */
    if (sv_eq_cstr(short_name, "NSObject")) nk = TC_NOM_CLASS;

    const char *orig_mod = sdk_v2_type_orig_module(v2, st);
    uint32_t idx = tc_add_typedef(ctx, sv_from_cstr(orig_mod), short_name, nk);
    ctx->typedefs[idx].is_from_sdk = true;
    ctx->typedefs[idx].sdk_v2_type_idx = sdk_idx;
    tc_set_type_of_entry(ctx, TC_TABLE_SDK, ctx->typedefs[idx].sdk_v2_type_idx, idx);
    ctx->typedefs[idx].sdk_v2_objc_idx = (st->objc_class_idx != SDK_V2_EMPTY_SLOT)
        ? st->objc_class_idx : TC_NO_INDEX;
    tc_set_type_of_entry(ctx, TC_TABLE_OBJC, ctx->typedefs[idx].sdk_v2_objc_idx, idx);
    ctx->typedefs[idx].sdk_v2_is_c_struct =
        (st->kind == SDK_V2_TYPE_STRUCT) && ((st->flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) != 0);
    ctx->typedefs[idx].open_inits = headers_add_inits(v2, st);
    /* A C type such as a graphics context is known by its Swift extensions
     * only. It is usually a class, and most of its members are missing. */
    ctx->typedefs[idx].only_extended = st->kind == SDK_V2_TYPE_STRUCT && !st->flags &&
        st->objc_class_idx == SDK_V2_EMPTY_SLOT;

    if (unknown) {
        ctx->typedefs[idx].alias_target = tc_mk_unknown(ctx);
        return idx;
    }

    TcGenParamInfo *gps = NULL;
    uint32_t ng = 0;
    /* The image says which associated types of a protocol are its primary ones; as parameters they would be types of
     * their own beside them. */
    if (nk != TC_NOM_PROTOCOL || !ctx->opts.image) parse_sdk_generic_params(ctx, sdk_v2_str(v2, st->generic_params_off), &gps, &ng);
    if (!ng && st->parent_type_idx != SDK_V2_EMPTY_SLOT) {
        /* A nested type is generic over the parameters of its owner. */
        uint32_t owner = sdk_v2_register_type_ptr(ctx, &v2->types[st->parent_type_idx]);
        if (owner != TC_NO_INDEX && ctx->typedefs[owner].gen_param_count) {
            const TcTypeDef *od = &ctx->typedefs[owner];
            gps = od->gen_params;
            ng = od->gen_param_count;
            ctx->typedefs[idx].outer_name_len = od->outer_name_len ? od->outer_name_len : od->name.len;
        }
    }
    /* The primary associated types of a protocol are members of it, which the image has. */
    if (nk == TC_NOM_PROTOCOL && ctx->opts.image) ng = 0;
    if (ng > 0) {
        ctx->typedefs[idx].gen_params = gps;
        ctx->typedefs[idx].gen_param_count = ng;
        tc_place_gens(ctx, NULL, 0, gps, ng);
        for (uint32_t i = 0; nk == TC_NOM_PROTOCOL && i < ng; ++i) tc_note_primary(ctx, gps[i].id, gps[i].name);
    }

    const char *conf = sdk_v2_str(v2, st->conformances_off);
    const char *base = NULL;
    if (st->objc_class_idx != SDK_V2_EMPTY_SLOT && st->objc_class_idx < v2->hdr->nobjc_classes) {
        const char *listed = sdk_v2_str(v2, v2->objc_classes[st->objc_class_idx].super_name_off);
        base = objc_superclass(ctx, short_name, NULL);
        if (!base) base = listed;
    }
    bool conforms = conf && conf[0];
    if (base && base[0]) conf = conforms ? tc_arena_printf(&ctx->arena, "%s,%s", base, conf) : base;
    tc_parse_sdk_csv_inherits(ctx, idx, conf);

    if (st->kind == SDK_V2_TYPE_TYPEALIAS) {
        const char *ut = sdk_v2_str(v2, st->underlying_type_off);
        if (ut && ut[0]) {
            StrView ut_sv = sv_from_cstr(ut);
            if (!sv_eq(ut_sv, short_name)) {
                TcType *target = tc_parse_sdk_type_sv(ctx, ut_sv, gps, ng);
                ctx->typedefs[idx].alias_target = target;
            }
        }
    }
    return idx;
}

static uint32_t sdk_v2_register_objc_class_ptr(TcContext *ctx, const SdkV2ObjcClass *cls) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || !cls) return TC_NO_INDEX;
    uint32_t oidx = (uint32_t)(cls - v2->objc_classes);
    uint32_t known = tc_type_of_entry(ctx, TC_TABLE_OBJC, oidx);
    if (known != TC_NO_INDEX) return known;
    StrView short_name = sv_from_cstr(sdk_v2_str(v2, cls->name_off));
    uint32_t existing = tc_find_typedef_idx(ctx, short_name);
    if (existing != TC_NO_INDEX && !ctx->typedefs[existing].is_from_sdk && !ctx->typedefs[existing].ast_decl) {
        return existing;
    }
    TcNomKind nk = (cls->flags & SDK_V2_OBJC_FLAG_PROTOCOL) ? TC_NOM_PROTOCOL : TC_NOM_CLASS;
    /* NSObject collides with protocol NSObject in RSWK2; treat as a class. */
    if (sv_eq_cstr(short_name, "NSObject")) nk = TC_NOM_CLASS;
    const char *mod = (cls->mod_idx < v2->hdr->nmodules)
        ? sdk_v2_str(v2, v2->modules[cls->mod_idx].name_off) : "";
    uint32_t idx = tc_add_typedef(ctx, sv_from_cstr(mod), short_name, nk);
    ctx->typedefs[idx].is_from_sdk = true;
    ctx->typedefs[idx].sdk_v2_objc_idx = oidx;
    tc_set_type_of_entry(ctx, TC_TABLE_OBJC, ctx->typedefs[idx].sdk_v2_objc_idx, idx);
    const char *sup = objc_superclass(ctx, short_name, sdk_v2_str(v2, cls->super_name_off));
    const char *protos = sdk_v2_str(v2, cls->protocols_off);
    if (sup && sup[0] && protos && protos[0]) {
        char *comb = tc_arena_printf(&ctx->arena, "%s,%s", sup, protos);
        tc_parse_sdk_csv_inherits(ctx, idx, comb);
    } else if (sup && sup[0]) {
        tc_parse_sdk_csv_inherits(ctx, idx, sup);
    } else if (protos && protos[0]) {
        tc_parse_sdk_csv_inherits(ctx, idx, protos);
    }
    return idx;
}

static uint32_t sdk_v2_find_and_register_type(TcContext *ctx, StrView mod_hint, StrView short_name) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2) return TC_NO_INDEX;
    char nbuf[128];
    if (short_name.len == 0 || short_name.len >= sizeof(nbuf)) return TC_NO_INDEX;
    memcpy(nbuf, short_name.ptr, short_name.len);
    nbuf[short_name.len] = '\0';

    const SdkV2Type *st = NULL;
    char mbuf[64];
    bool listed = may_be_sdk_type(ctx, short_name);
    if (listed && mod_hint.len > 0 && mod_hint.len < sizeof(mbuf)) {
        memcpy(mbuf, mod_hint.ptr, mod_hint.len);
        mbuf[mod_hint.len] = '\0';
        st = sdk_v2_find_type(v2, mbuf, nbuf);
    }
    if (!st && listed) {
        for (uint32_t i = 0; i < ctx->import_count; i++) {
            StrView im = ctx->imports[i];
            if (im.len == 0 || im.len >= sizeof(mbuf)) continue;
            memcpy(mbuf, im.ptr, im.len);
            mbuf[im.len] = '\0';
            st = sdk_v2_find_type(v2, mbuf, nbuf);
            if (st) break;
        }
    }
    if (st && only_a_name(v2, st)) {
        /* Another module can hold the same type with its members. */
        for (uint32_t i = 0; i < v2->hdr->nmodules; ++i) {
            const SdkV2Type *full = sdk_v2_find_type(v2, sdk_v2_str(v2, v2->modules[i].name_off), nbuf);
            if (!full || !(full->flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) || only_a_name(v2, full)) continue;
            st = full;
            break;
        }
    }
    if (st) return sdk_v2_register_type_ptr(ctx, st);

    /* Fallback: ObjC class/protocol table (only if imported module matches or any import loaded) */
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(v2, nbuf);
    if (cls && cls->mod_idx < v2->hdr->nmodules) {
        const char *cmod = sdk_v2_str(v2, v2->modules[cls->mod_idx].name_off);
        bool mod_ok = false;
        if (mod_hint.len > 0 && sv_eq_cstr(mod_hint, cmod)) mod_ok = true;
        for (uint32_t i = 0; !mod_ok && i < ctx->import_count; i++) {
            StrView im = ctx->imports[i];
            if (sv_eq_cstr(im, cmod)) { mod_ok = true; break; }
            char ibuf[64];
            if (im.len > 0 && im.len < sizeof(ibuf)) {
                memcpy(ibuf, im.ptr, im.len);
                ibuf[im.len] = '\0';
                /* Allow transitive re-exported ObjC classes (e.g. UIView via MapKit/SwiftUI) */
                const SdkV2Type *re = sdk_v2_find_type(v2, ibuf, nbuf);
                if (re) return sdk_v2_register_type_ptr(ctx, re);
                if (strcmp(cmod, "Foundation") == 0 || strcmp(cmod, "CoreGraphics") == 0 ||
                    strcmp(cmod, "QuartzCore") == 0 || strcmp(cmod, "UIKit") == 0 ||
                    strcmp(cmod, "ObjectiveC") == 0) {
                    if (sv_eq_cstr(im, "UIKit") || sv_eq_cstr(im, "MapKit") ||
                        sv_eq_cstr(im, "AVFoundation") || sv_eq_cstr(im, "SwiftUI") ||
                        sv_eq_cstr(im, "Foundation") || sv_eq_cstr(im, "CoreLocation")) {
                        mod_ok = true;
                        break;
                    }
                }
            }
        }
        if (mod_ok) return sdk_v2_register_objc_class_ptr(ctx, cls);
    }
    return TC_NO_INDEX;
}

static uint32_t find_and_register_type(TcContext *ctx, StrView mod_hint, StrView short_name);

uint32_t tc_sdk_find_and_register_type(TcContext *ctx, StrView mod_hint, StrView short_name) {
    uint64_t key = tc_miss_key(ctx, mod_hint, sv_empty(), short_name);
    if (tc_is_miss(ctx, key)) return TC_NO_INDEX;
    uint32_t found = find_and_register_type(ctx, mod_hint, short_name);
    if (found == TC_NO_INDEX) tc_add_miss(ctx, key);
    return found;
}

static uint32_t find_and_register_type(TcContext *ctx, StrView mod_hint, StrView short_name) {
    if (ctx->opts.sdk_v2) {
        uint32_t idx = sdk_v2_find_and_register_type(ctx, mod_hint, short_name);
        if (idx != TC_NO_INDEX) return idx;
    }
    if (!ctx->opts.sdk) return TC_NO_INDEX;
    const SdkSwift *sdk = ctx->opts.sdk;
    char nbuf[128];
    if (short_name.len == 0 || short_name.len >= sizeof(nbuf) || !may_be_sdk_type(ctx, short_name)) return TC_NO_INDEX;
    memcpy(nbuf, short_name.ptr, short_name.len);
    nbuf[short_name.len] = '\0';

    const SdkType *st = NULL;
    char mbuf[64];
    if (mod_hint.len > 0 && mod_hint.len < sizeof(mbuf)) {
        memcpy(mbuf, mod_hint.ptr, mod_hint.len);
        mbuf[mod_hint.len] = '\0';
        st = sdk_find_type(sdk, mbuf, nbuf);
    }
    if (!st) {
        for (uint32_t i = 0; i < ctx->import_count; i++) {
            StrView im = ctx->imports[i];
            if (im.len == 0 || im.len >= sizeof(mbuf)) continue;
            memcpy(mbuf, im.ptr, im.len);
            mbuf[im.len] = '\0';
            st = sdk_find_type(sdk, mbuf, nbuf);
            if (st) break;
        }
    }
    if (!st) return TC_NO_INDEX;

    const char *orig_mod = sdk_type_orig_module(sdk, st);
    uint32_t sdk_idx = (uint32_t)(st - sdk->types);
    uint32_t known = tc_type_of_entry(ctx, TC_TABLE_SDK1, sdk_idx);
    if (known != TC_NO_INDEX) return known;

    /* Reuse existing stub if same name already exists from user/builtin? Prefer user/builtin. */
    uint32_t existing = tc_find_exact_type(ctx, short_name, false);
    if (existing != TC_NO_INDEX && !ctx->typedefs[existing].is_from_sdk) {
        return existing;
    }

    TcNomKind nk = TC_NOM_STRUCT;
    if (st->kind == SDK_TYPE_CLASS) nk = TC_NOM_CLASS;
    else if (st->kind == SDK_TYPE_ENUM) nk = TC_NOM_ENUM;
    else if (st->kind == SDK_TYPE_PROTOCOL) nk = TC_NOM_PROTOCOL;
    else if (st->kind == SDK_TYPE_ACTOR) nk = TC_NOM_ACTOR;
    else if (st->kind == SDK_TYPE_TYPEALIAS) nk = TC_NOM_TYPEALIAS;

    uint32_t idx = tc_add_typedef(ctx, sv_from_cstr(orig_mod), short_name, nk);
    ctx->typedefs[idx].is_from_sdk = true;
    ctx->typedefs[idx].sdk_type_idx = sdk_idx;
    tc_set_type_of_entry(ctx, TC_TABLE_SDK1, ctx->typedefs[idx].sdk_type_idx, idx);

    TcGenParamInfo *gps = NULL;
    uint32_t ng = 0;
    parse_sdk_generic_params(ctx, sdk_str(sdk, st->generic_params_off), &gps, &ng);
    if (ng > 0) {
        ctx->typedefs[idx].gen_params = gps;
        ctx->typedefs[idx].gen_param_count = ng;
    }

    return idx;
}

static StrView strip_type_prefix_attrs(StrView s) {
    s = tc_sv_trim(s);
    for (;;) {
        if (sv_starts_with_cstr(s, "@")) {
            uint32_t i = 1;
            int paren = 0;
            while (i < s.len) {
                if (s.ptr[i] == '(') paren++;
                else if (s.ptr[i] == ')') paren--;
                else if (paren == 0 && isspace((unsigned char)s.ptr[i])) break;
                i++;
            }
            s = tc_sv_trim(sv_make(s.ptr + i, s.len - i));
            continue;
        }
        const char *specs[] = { "__owned ", "consuming ", "borrowing ", "__shared ", "sending ", "any ", "some ", "inout " };
        bool stripped = false;
        for (size_t k = 0; k < sizeof(specs) / sizeof(specs[0]); k++) {
            if (sv_starts_with_cstr(s, specs[k])) {
                size_t pl = strlen(specs[k]);
                s = tc_sv_trim(sv_make(s.ptr + pl, s.len - (uint32_t)pl));
                stripped = true;
                break;
            }
        }
        if (!stripped) break;
    }
    return s;
}

int tc_find_top_level_char(StrView s, char target) {
    int paren = 0, bracket = 0, angle = 0;
    for (uint32_t i = 0; i < s.len; i++) {
        char c = s.ptr[i];
        if (c == target && paren == 0 && bracket == 0 && angle == 0) return (int)i;
        if (c == '(') paren++;
        else if (c == ')') paren--;
        else if (c == '[') bracket++;
        else if (c == ']') bracket--;
        else if (c == '<') angle++;
        else if (c == '>') { if (angle > 0) angle--; }
    }
    return -1;
}

static int find_top_level_arrow(StrView s) {
    int paren = 0, bracket = 0, angle = 0;
    for (uint32_t i = 0; i + 1 < s.len; i++) {
        char c = s.ptr[i];
        if (c == '(') paren++;
        else if (c == ')') paren--;
        else if (c == '[') bracket++;
        else if (c == ']') bracket--;
        else if (c == '<') angle++;
        else if (c == '>') { if (angle > 0) angle--; }
        else if (c == '-' && s.ptr[i + 1] == '>' && paren == 0 && bracket == 0 && angle == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* Element, Self.Element or S.Iterator.Element inside a library signature. */
static TcType *sdk_dependent_member(TcContext *ctx, StrView path,
                                    const TcGenParamInfo *gens, uint32_t gen_count) {
    uint32_t dot = 0;
    while (dot < path.len && path.ptr[dot] != '.') ++dot;
    StrView root = sv_make(path.ptr, dot);
    TcType *ty = NULL;
    if (sv_eq_cstr(root, "Self")) ty = ctx->sdk_self;
    for (uint32_t i = gen_count; !ty && i; --i)
        if (sv_eq(gens[i - 1u].name, root)) ty = tc_mk_gen(ctx, gens[i - 1u].name, gens[i - 1u].id);
    if (!ty) return sv_eq_cstr(root, "Self") ? tc_mk_error(ctx) : NULL;
    while (dot < path.len) {
        uint32_t start = ++dot;
        while (dot < path.len && path.ptr[dot] != '.') ++dot;
        StrView name = sv_make(path.ptr + start, dot - start);
        /* A qualified member can repeat the module of its protocol. */
        char module[64];
        if (dot < path.len && name.len < sizeof(module)) {
            memcpy(module, name.ptr, name.len);
            module[name.len] = '\0';
            if (ctx->opts.sdk_v2 && sdk_v2_find_module(ctx->opts.sdk_v2, module, NULL)) continue;
        }
        ty = tc_project_type(ctx, ty, name);
        if (!ty || tc_resolve(ctx, ty)->kind == TC_TY_ERROR) return tc_mk_error(ctx);
    }
    return ty;
}

/* Module.Outer.Inner, where an extension spells the module again before
 * the nested name. */
static uint32_t sdk_type_at_path(TcContext *ctx, StrView path) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    char plain[256], module[64] = "", part[128];
    size_t n = 0;
    if (!v2 || path.len >= sizeof(plain)) return TC_NO_INDEX;
    for (uint32_t i = 0; i < path.len;) {
        uint32_t start = i;
        while (i < path.len && path.ptr[i] != '.') ++i;
        uint32_t len = i++ - start;
        if (!len || len >= sizeof(part)) return TC_NO_INDEX;
        memcpy(part, path.ptr + start, len);
        part[len] = '\0';
        if (i < path.len && sdk_v2_find_module(v2, part, NULL)) {
            if (!start && len < sizeof(module)) memcpy(module, part, len + 1u);
            continue;
        }
        if (n) plain[n++] = '.';
        memcpy(plain + n, part, len);
        n += len;
    }
    plain[n] = '\0';
    const SdkV2Type *type = module[0] ? sdk_v2_find_type(v2, module, plain) : NULL;
    for (uint32_t i = 0; !type && i < ctx->import_count; ++i) {
        StrView im = ctx->imports[i];
        if (!im.len || im.len >= sizeof(module)) continue;
        memcpy(module, im.ptr, im.len);
        module[im.len] = '\0';
        type = sdk_v2_find_type(v2, module, plain);
    }
    return type ? sdk_v2_register_type_ptr(ctx, type) : TC_NO_INDEX;
}

/* A library type declared inside another library type. */
uint32_t tc_sdk_nested_type(TcContext *ctx, uint32_t owner, StrView name) {
    const TcTypeDef *td = &ctx->typedefs[owner];
    char path[256];
    if (!ctx->opts.sdk_v2 || td->ast_decl || td->module.len + td->name.len + name.len + 3u > sizeof(path) ||
        !may_be_sdk_type(ctx, name)) return TC_NO_INDEX;
    uint64_t key = tc_miss_key(ctx, td->module, td->name, name);
    if (tc_is_miss(ctx, key)) return TC_NO_INDEX;
    int n = snprintf(path, sizeof(path), "%.*s.%.*s.%.*s", (int)td->module.len, td->module.ptr,
                     (int)td->name.len, td->name.ptr, (int)name.len, name.ptr);
    uint32_t found = sdk_type_at_path(ctx, sv_make(path, (uint32_t)n));
    if (found == TC_NO_INDEX) tc_add_miss(ctx, key);
    return found;
}

static StrView last_path_part(StrView path) {
    uint32_t start = path.len;
    while (start && path.ptr[start - 1u] != '.') --start;
    return sv_make(path.ptr + start, path.len - start);
}

/* Module.Owner<Args>.Module.Member, where Member is a nested type or an
 * associated type of the specialized owner. */
static TcType *sdk_member_of_specialized(TcContext *ctx, StrView s, const TcGenParamInfo *gens,
                                         uint32_t gen_count) {
    uint32_t open = 0, close;
    int depth = 0;
    while (open < s.len && s.ptr[open] != '<') ++open;
    for (close = open; close < s.len; ++close) {
        if (s.ptr[close] == '<') ++depth;
        else if (s.ptr[close] == '>' && s.ptr[close - 1] != '-' && --depth == 0) break;
    }
    if (!open || close + 2u >= s.len || s.ptr[close + 1] != '.') return NULL;
    TcType *owner = tc_parse_sdk_type_sv(ctx, sv_make(s.ptr, close + 1u), gens, gen_count);
    for (uint32_t i = close + 2u; i < s.len; ++i) {
        uint32_t start = i;
        while (i < s.len && s.ptr[i] != '.') ++i;
        StrView part = sv_make(s.ptr + start, i - start);
        char name[192];
        owner = tc_resolve(ctx, owner);
        if (!part.len || part.len >= sizeof(name) || owner->kind == TC_TY_ERROR) return tc_mk_error(ctx);
        memcpy(name, part.ptr, part.len);
        name[part.len] = '\0';
        if (i < s.len && sdk_v2_find_module(ctx->opts.sdk_v2, name, NULL)) continue;
        uint32_t tid = owner->kind == TC_TY_NOMINAL ? owner->as.nominal.type_def_idx : TC_NO_INDEX;
        const SdkV2Type *nested = NULL;
        if (tid < ctx->typedef_count && ctx->typedefs[tid].name.len + part.len + 2u < sizeof(name)) {
            const TcTypeDef *td = &ctx->typedefs[tid];
            snprintf(name, sizeof(name), "%.*s.%.*s", (int)td->name.len, td->name.ptr,
                     (int)part.len, part.ptr);
            char module[64];
            if (td->module.len < sizeof(module)) {
                memcpy(module, td->module.ptr, td->module.len);
                module[td->module.len] = '\0';
                nested = sdk_v2_find_type(ctx->opts.sdk_v2, module, name);
            }
        }
        if (nested && nested->kind != SDK_V2_TYPE_TYPEALIAS) {
            tid = sdk_v2_register_type_ptr(ctx, nested);
            const TcTypeDef *td = tid == TC_NO_INDEX ? NULL : &ctx->typedefs[tid];
            if (!td || td->gen_param_count != owner->as.nominal.type_arg_count) return tc_mk_error(ctx);
            owner = tc_mk_nominal(ctx, td->module, td->name, owner->as.nominal.type_args,
                                  owner->as.nominal.type_arg_count, tid);
        } else {
            owner = tc_project_type(ctx, owner, part);
            if (!owner) return tc_mk_error(ctx);
        }
    }
    return owner;
}

static TcType *parse_table_type(TcContext *ctx, StrView s, const TcGenParamInfo *gens, uint32_t gen_count);

/* Whether the attributes written before a function type include this one. */
static bool names_attribute(StrView attrs, const char *name) {
    size_t len = strlen(name);
    for (uint32_t i = 0; i + len <= attrs.len; ++i)
        if (!memcmp(attrs.ptr + i, name, len)) return true;
    return false;
}

static int open_paren(StrView s) {
    for (uint32_t i = 0; i < s.len; ++i)
        if (s.ptr[i] == '(') return (int)i;
    return -1;
}

TcType *tc_parse_sdk_type_sv(TcContext *ctx, StrView raw,
                             const TcGenParamInfo *gens, uint32_t gen_count) {
    StrView s = strip_type_prefix_attrs(raw);
    TcType *ty = parse_table_type(ctx, s, gens, gen_count);
    /* Words are only removed in front of the type. */
    StrView words = tc_sv_trim(sv_make(raw.ptr, (uint32_t)(s.ptr - raw.ptr)));
    if (words.len && s.len && s.ptr[0] == '(' && ty->kind == TC_TY_FUNC) {
        ty->as.func.is_escaping = names_attribute(words, "@escaping");
        ty->as.func.is_sendable = names_attribute(words, "@Sendable");
        ty->as.func.is_main_actor = names_attribute(words, "MainActor");
        ty->as.func.is_isolated_any = names_attribute(words, "@isolated(any)");
    }
    bool some = words.len >= 4u && !memcmp(words.ptr + words.len - 4u, "some", 4);
    return some ? tc_mk_opaque(ctx, ty, NULL) : ty;
}

static TcType *parse_table_type(TcContext *ctx, StrView s, const TcGenParamInfo *gens, uint32_t gen_count) {
    if (s.len == 0) return tc_mk_void(ctx);

    /* Variadic suffix "..." */
    if (s.len > 3 && memcmp(s.ptr + s.len - 3, "...", 3) == 0) {
        s = tc_sv_trim(sv_make(s.ptr, s.len - 3));
    }

    /* Function type: (...) [async] [throws(...)] -> Ret */
    int arrow = find_top_level_arrow(s);
    if (arrow > 0 && s.ptr[0] == '(') {
        int close = -1;
        int depth = 0;
        for (uint32_t i = 0; i < (uint32_t)arrow; i++) {
            if (s.ptr[i] == '(') depth++;
            else if (s.ptr[i] == ')') {
                depth--;
                if (depth == 0) { close = (int)i; break; }
            }
        }
        if (close > 0) {
            StrView pstr = tc_sv_trim(sv_make(s.ptr + 1, (uint32_t)close - 1));
            StrView ret_str = tc_sv_trim(sv_make(s.ptr + arrow + 2, s.len - (uint32_t)arrow - 2));
            StrView mid = sv_make(s.ptr + close + 1, (uint32_t)(arrow - close - 1));
            bool is_throws = (strstr(tc_sv_to_cstr(&ctx->arena, mid), "throws") != NULL);
            bool is_async = (strstr(tc_sv_to_cstr(&ctx->arena, mid), "async") != NULL);
            TcFuncParam tmp[16];
            uint32_t np = 0;
            if (pstr.len > 0) {
                uint32_t start = 0;
                int dp = 0, db = 0, da = 0;
                for (uint32_t i = 0; i <= pstr.len; i++) {
                    char c = (i < pstr.len) ? pstr.ptr[i] : ',';
                    if (c == '(') dp++;
                    else if (c == ')') dp--;
                    else if (c == '[') db++;
                    else if (c == ']') db--;
                    else if (c == '<') da++;
                    else if (c == '>') { if (da > 0) da--; }
                    else if (c == ',' && dp == 0 && db == 0 && da == 0) {
                        if (np < 16u) {
                            StrView part = tc_sv_trim(sv_make(pstr.ptr + start, i - start));
                            /* Handle "_ name: Type" inside function param */
                            int colon = tc_find_top_level_char(part, ':');
                            if (colon > 0) {
                                part = tc_sv_trim(sv_make(part.ptr + colon + 1, part.len - (uint32_t)colon - 1));
                            }
                            bool is_io = sv_starts_with_cstr(part, "inout ");
                            memset(&tmp[np], 0, sizeof(tmp[np]));
                            tmp[np].type = tc_parse_sdk_type_sv(ctx, part, gens, gen_count);
                            tmp[np].is_inout = is_io;
                            tmp[np].facts = tc_param_facts_text(ctx, part, tmp[np].type, false);
                            np++;
                        }
                        start = i + 1;
                    }
                }
            }
            /* A module file writes an optional function without parentheses, so
             * a last ? can belong to the function or to its result. Nothing
             * but the former makes sense for Void. */
            bool either = ctx->rmod_type_module.len && ret_str.len && ret_str.ptr[ret_str.len - 1u] == '?';
            bool optional = either && (sv_eq_cstr(ret_str, "Void?") || sv_eq_cstr(ret_str, "()?"));
            if (either && !optional) return tc_mk_unknown(ctx);
            if (optional) --ret_str.len;
            TcType *fn = tc_mk_func(ctx, tmp, np, tc_parse_sdk_type_sv(ctx, ret_str, gens, gen_count),
                                    is_throws, is_async);
            int open = open_paren(mid);
            if (is_throws && open >= 0) {
                StrView error = sv_make(mid.ptr + open + 1, mid.len - (uint32_t)open - 1);
                while (error.len && error.ptr[error.len - 1] != ')') --error.len;
                if (error.len) --error.len;
                tc_set_thrown(ctx, fn, tc_parse_sdk_type_sv(ctx, error, gens, gen_count));
            }
            return optional ? tc_mk_opt(ctx, fn) : fn;
        }
    }

    if (tc_find_top_level_char(s, '&') > 0) return tc_parse_composition(ctx, s, gens, gen_count);

    /* Optional / IUO suffix */
    if (s.len > 1 && (s.ptr[s.len - 1] == '?' || s.ptr[s.len - 1] == '!')) {
        TcType *wrapped = tc_parse_sdk_type_sv(ctx, sv_make(s.ptr, s.len - 1), gens, gen_count);
        return s.ptr[s.len - 1] == '!' ? tc_mk_iuo(ctx, wrapped) : tc_mk_opt(ctx, wrapped);
    }

    /* Array / Dictionary syntax */
    if (s.len >= 2 && s.ptr[0] == '[' && s.ptr[s.len - 1] == ']') {
        StrView inner = tc_sv_trim(sv_make(s.ptr + 1, s.len - 2));
        int colon = tc_find_top_level_char(inner, ':');
        if (colon >= 0) {
            StrView k = sv_make(inner.ptr, (uint32_t)colon);
            StrView v = sv_make(inner.ptr + colon + 1, inner.len - (uint32_t)colon - 1);
            return tc_mk_dict(ctx, tc_parse_sdk_type_sv(ctx, k, gens, gen_count),
                              tc_parse_sdk_type_sv(ctx, v, gens, gen_count));
        }
        return tc_mk_array(ctx, tc_parse_sdk_type_sv(ctx, inner, gens, gen_count));
    }

    /* Tuple or parenthesized type */
    if (s.len >= 2 && s.ptr[0] == '(' && s.ptr[s.len - 1] == ')') {
        StrView inner = tc_sv_trim(sv_make(s.ptr + 1, s.len - 2));
        if (inner.len == 0) return tc_mk_void(ctx);
        int comma = tc_find_top_level_char(inner, ',');
        if (comma < 0) return tc_parse_sdk_type_sv(ctx, inner, gens, gen_count);
        TcTupleElem tmp[16];
        uint32_t ne = 0;
        uint32_t start = 0;
        int dp = 0, db = 0, da = 0;
        for (uint32_t i = 0; i <= inner.len; i++) {
            char c = (i < inner.len) ? inner.ptr[i] : ',';
            if (c == '(') dp++;
            else if (c == ')') dp--;
            else if (c == '[') db++;
            else if (c == ']') db--;
            else if (c == '<') da++;
            else if (c == '>') { if (da > 0) da--; }
            else if (c == ',' && dp == 0 && db == 0 && da == 0) {
                if (ne < 16u) {
                    StrView part = tc_sv_trim(sv_make(inner.ptr + start, i - start));
                    int col = tc_find_top_level_char(part, ':');
                    if (col > 0) {
                        tmp[ne].label = arena_copy_sv(&ctx->arena, tc_sv_trim(sv_make(part.ptr, (uint32_t)col)));
                        part = tc_sv_trim(sv_make(part.ptr + col + 1, part.len - (uint32_t)col - 1));
                    } else {
                        tmp[ne].label = sv_empty();
                    }
                    tmp[ne].type = tc_parse_sdk_type_sv(ctx, part, gens, gen_count);
                    ne++;
                }
                start = i + 1;
            }
        }
        return tc_mk_tuple(ctx, tmp, ne);
    }

    /* T.Type is the metatype of T and no member of it. */
    if (s.len > 5 && memcmp(s.ptr + s.len - 5, ".Type", 5) == 0)
        return tc_mk_meta(ctx, tc_parse_sdk_type_sv(ctx, sv_make(s.ptr, s.len - 5), gens, gen_count));

    /* Split generic args `<...>` */
    StrView base = s;
    StrView gargs_str = sv_empty();
    int lt = tc_find_top_level_char(s, '<');
    if (lt > 0 && s.ptr[s.len - 1] != '>' && ctx->opts.sdk_v2) {
        TcType *member = sdk_member_of_specialized(ctx, s, gens, gen_count);
        if (member) return member;
    }
    if (lt > 0 && s.ptr[s.len - 1] == '>') {
        base = tc_sv_trim(sv_make(s.ptr, (uint32_t)lt));
        gargs_str = tc_sv_trim(sv_make(s.ptr + lt + 1, s.len - (uint32_t)lt - 2));
    }

    /* Extract module prefix and short name (handle `Swift.Array`, `SwiftUICore.Font.SwiftUICore.Weight`, etc.) */
    StrView mod_hint = sv_empty();
    StrView short_name = base;
    /* Last segment after '.' */
    int last_dot = -1;
    for (int i = (int)base.len - 1; i >= 0; i--) {
        if (base.ptr[i] == '.') { last_dot = i; break; }
    }
    if (last_dot > 0) {
        short_name = sv_make(base.ptr + last_dot + 1, base.len - (uint32_t)last_dot - 1);
        /* First segment is usually module */
        int first_dot = 0;
        while ((uint32_t)first_dot < base.len && base.ptr[first_dot] != '.') first_dot++;
        mod_hint = sv_make(base.ptr, (uint32_t)first_dot);
    }

    /* Match generic param in scope */
    if (gargs_str.len == 0 && (last_dot < 0 || sv_eq_cstr(mod_hint, "Self"))) {
        /* The parameter of a method, listed last, hides one of the same name of the type
         * that it is used on. Self.Name is never that of the method. */
        for (uint32_t i = 0; i < gen_count; i++) {
            const TcGenParamInfo *g = &gens[last_dot < 0 ? gen_count - 1u - i : i];
            if (sv_eq(g->name, short_name)) return tc_mk_gen(ctx, g->name, g->id);
        }
        /* A parameter of the body around the call is not the Self.Output of the receiver, even
         * if both have the same name. */
        TcType *own = last_dot > 0 && ctx->sdk_self ? tc_resolve(ctx, ctx->sdk_self) : NULL;
        if (own && own->kind == TC_TY_NOMINAL) return sdk_dependent_member(ctx, base, gens, gen_count);
        uint32_t gid = 0;
        if (tc_lookup_active_gen(ctx, short_name, &gid)) {
            return tc_mk_gen(ctx, short_name, gid);
        }
    }

    if (sv_eq_cstr(short_name, "Any")) return tc_mk_any(ctx);
    if (sv_eq_cstr(short_name, "AnyObject")) return tc_mk_any_object(ctx);
    if (ctx->sdk_self && last_dot < 0 && sv_eq_cstr(base, "Self")) return ctx->sdk_self;
    if (last_dot > 0 && gargs_str.len == 0) {
        TcType *member = sdk_dependent_member(ctx, base, gens, gen_count);
        if (member) return member;
    }
    TcPrimKind pk;
    bool swift_root = last_dot < 0 || (sv_eq_cstr(mod_hint, "Swift") &&
                                       (uint32_t)last_dot == mod_hint.len);
    if ((swift_root || sv_eq_cstr(short_name, "CGFloat")) && tc_lookup_prim_kind(short_name, &pk)) {
        return tc_mk_prim(ctx, pk);
    }

    /* Parse generic type args */
    TcType *few[8], **gargs = few;
    size_t capacity = sizeof few / sizeof *few;
    uint32_t nga = 0;
    if (gargs_str.len > 0) {
        uint32_t start = 0;
        int dp = 0, db = 0, da = 0;
        for (uint32_t i = 0; i <= gargs_str.len; i++) {
            char c = (i < gargs_str.len) ? gargs_str.ptr[i] : ',';
            if (c == '(') dp++;
            else if (c == ')') dp--;
            else if (c == '[') db++;
            else if (c == ']') db--;
            else if (c == '<') da++;
            else if (c == '>' && da > 0 && gargs_str.ptr[i - 1] != '-') da--;
            else if (c == ',' && dp == 0 && db == 0 && da == 0) {
                if (nga == capacity) {
                    capacity *= 2;
                    TcType **more = TC_SCRATCH_N(ctx, TcType *, capacity);
                    memcpy(more, gargs, nga * sizeof *more);
                    gargs = more;
                }
                StrView part = tc_sv_trim(sv_make(gargs_str.ptr + start, i - start));
                gargs[nga++] = tc_parse_sdk_type_sv(ctx, part, gens, gen_count);
                start = i + 1;
            }
        }
    }

    if (sv_eq_cstr(short_name, "Optional") && nga == 1) return tc_mk_opt(ctx, gargs[0]);
    if (sv_eq_cstr(short_name, "Array") && nga == 1) return tc_mk_array(ctx, gargs[0]);
    if (sv_eq_cstr(short_name, "Set") && nga == 1) return tc_mk_set(ctx, gargs[0]);
    if (sv_eq_cstr(short_name, "Dictionary") && nga == 2) return tc_mk_dict(ctx, gargs[0], gargs[1]);

    uint32_t td_idx = TC_NO_INDEX;
    if (last_dot > 0 && (uint32_t)last_dot > mod_hint.len) {
        /* A nested type is identified by its whole path. */
        td_idx = sdk_type_at_path(ctx, base);
        if (td_idx == TC_NO_INDEX && ctx->opts.sdk_v2) {
            /* Module.Owner.Module.Member can also be an alias that Owner declares. */
            uint32_t end = (uint32_t)last_dot;
            StrView qualifier = last_path_part(sv_make(base.ptr, end));
            char module[64];
            if (!nga && qualifier.len < sizeof(module) && qualifier.len + 1u < end) {
                memcpy(module, qualifier.ptr, qualifier.len);
                module[qualifier.len] = '\0';
                if (sdk_v2_find_module(ctx->opts.sdk_v2, module, NULL)) end -= qualifier.len + 1u;
            }
            StrView outer = sv_make(base.ptr, end);
            uint32_t owner = !nga && end > mod_hint.len ? sdk_type_at_path(ctx, outer) : TC_NO_INDEX;
            if (owner == TC_NO_INDEX || ctx->typedefs[owner].gen_param_count) return tc_mk_error(ctx);
            TcType *member = tc_project_type(ctx, tc_build_owner_self_type(ctx, &ctx->typedefs[owner], owner), short_name);
            return member ? member : tc_mk_error(ctx);
        }
        if (td_idx != TC_NO_INDEX) {
            const TcTypeDef *td = &ctx->typedefs[td_idx];
            if (td->kind == TC_NOM_TYPEALIAS)
                return td->alias_target ? td->alias_target : tc_mk_error(ctx);
            if (td->gen_param_count != nga) return tc_mk_error(ctx);
            return tc_mk_nominal(ctx, td->module, td->name, gargs, nga, td_idx);
        }
    }
    /* What a source text says without a module is the closest type of that name, which can stand in a body. */
    if (ctx->source_names && !mod_hint.len) {
        bool unclear;
        td_idx = tc_closest_type(ctx, short_name, &unclear);
        if (unclear) return tc_mk_error(ctx);
    }
    if (td_idx == TC_NO_INDEX) td_idx = tc_find_typedef_idx_in_mod(ctx, mod_hint.len ? mod_hint : ctx->rmod_type_module, short_name);
    if (td_idx == TC_NO_INDEX && !mod_hint.len) td_idx = tc_find_typedef_idx(ctx, short_name);
    /* A signature read from a table never means a type of this module. */
    if (td_idx != TC_NO_INDEX && ctx->typedefs[td_idx].ast_decl && !ctx->source_names &&
        !sv_eq_cstr(mod_hint, "Main"))
        td_idx = tc_find_exact_type(ctx, short_name, false);
    if (td_idx == TC_NO_INDEX) {
        td_idx = tc_sdk_find_and_register_type(ctx, mod_hint, short_name);
    }
    /* A name without a module belongs to the one that declares the member. */
    if (td_idx == TC_NO_INDEX && !mod_hint.len && ctx->table_member) {
        const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
        td_idx = tc_sdk_find_and_register_type(
            ctx, sv_from_cstr(sdk_v2_str(v2, v2->modules[ctx->table_member->mod_idx].name_off)), short_name);
    }
    if (td_idx == TC_NO_INDEX && ctx->opts.sdk_v2) return tc_mk_error(ctx);
    if (ctx->source_names && td_idx != TC_NO_INDEX) {
        const TcTypeDef *td = &ctx->typedefs[td_idx];
        if (td->kind == TC_NOM_TYPEALIAS) {
            TcType *target = nga || td->gen_param_count ? NULL : tc_alias_target(ctx, td_idx);
            return target ? target : tc_mk_error(ctx);
        }
        return tc_mk_nominal(ctx, td->module, td->name, gargs, nga, td_idx);
    }
    return tc_mk_nominal(ctx, mod_hint, short_name, gargs, nga, td_idx);
}

static TcMemberDef read_member(TcContext *ctx, const SdkMember *sm, const TcTypeDef *owner_td, TcType *owner_self_ty);

/* Convert an SdkMember into a TcMemberDef (caller provides owner generics) */
TcMemberDef tc_sdk_member_to_def(TcContext *ctx, const SdkMember *sm,
                                 const TcTypeDef *owner_td,
                                 TcType *owner_self_ty) {
    uint32_t owner = (uint32_t)(owner_td - ctx->typedefs);
    const TcMemberDef *known = tc_read_member(ctx, sm, owner, owner_self_ty);
    if (known) return *known;
    TcMemberDef def = read_member(ctx, sm, owner_td, owner_self_ty);
    tc_keep_member(ctx, sm, owner, owner_self_ty, &def);
    return def;
}

static TcMemberDef read_member(TcContext *ctx, const SdkMember *sm, const TcTypeDef *owner_td, TcType *owner_self_ty) {
    const SdkSwift *sdk = ctx->opts.sdk;
    TcMemberDef md;
    memset(&md, 0, sizeof(md));
    md.name = sv_from_cstr(sdk_str(sdk, sm->name_off));
    md.is_static = (sm->flags & SDK_MEM_FLAG_STATIC) != 0;
    md.is_mutating = (sm->flags & SDK_MEM_FLAG_MUTATING) != 0;
    md.is_disfavored = (sm->flags & SDK_MEM_FLAG_DISFAVORED) != 0;
    md.is_failable_init = (sm->flags & SDK_MEM_FLAG_OPTIONAL_INIT) != 0;
    md.is_throws = (sm->flags & SDK_MEM_FLAG_THROWING) != 0;
    md.is_async = (sm->flags & SDK_MEM_FLAG_ASYNC) != 0;
    /* The table omits setters for many properties, so a var may have one. */
    md.is_mutable = sm->kind == SDK_MEMBER_VAR;
    md.setter_unknown = md.is_mutable && !(sm->flags & SDK_MEM_FLAG_HAS_SETTER);
    md.is_rethrows = (sm->flags & SDK_MEM_FLAG_RETHROWS) != 0;
    md.is_from_sdk = true;
    md.origin = TC_ORIGIN_SDK1;
    md.library = sm;
    md.owner_type_idx = (uint32_t)(owner_td - ctx->typedefs);

    /* Combine owner generics + member generics */
    TcGenParamInfo all_gens[32];
    uint32_t nall = 0;
    for (uint32_t i = 0; i < owner_td->gen_param_count && nall < 32u; i++) {
        all_gens[nall++] = owner_td->gen_params[i];
    }
    const char *gp_str = sdk_str(sdk, sm->generic_params_off);
    TcGenParamInfo mem_gens[TC_MAX_GEN_PARAMS];
    uint32_t nmg = 0;
    if (gp_str && gp_str[0] == '<') {
        const char *p = gp_str + 1;
        while (*p && *p != '>' && nmg < TC_MAX_GEN_PARAMS) {
            while (*p == ' ' || *p == ',') p++;
            const char *s = p;
            while (*p && *p != ',' && *p != '>' && *p != ':') p++;
            StrView gn = tc_sv_trim(sv_make(s, (uint32_t)(p - s)));
            if (gn.len > 0) {
                mem_gens[nmg] = (TcGenParamInfo){.name = arena_copy_sv(&ctx->arena, gn), .id = ctx->next_gen_id++};
                if (nall < 32u) all_gens[nall++] = mem_gens[nmg];
                nmg++;
            }
            while (*p && *p != ',' && *p != '>') p++;
        }
        if (nmg > 0) {
            md.gen_params = ARENA_ALLOC_N(&ctx->arena, TcGenParamInfo, nmg);
            memcpy(md.gen_params, mem_gens, sizeof(TcGenParamInfo) * nmg);
            md.gen_param_count = nmg;
        }
    }

    if (sm->kind == SDK_MEMBER_VAR || sm->kind == SDK_MEMBER_LET || sm->kind == SDK_MEMBER_CASE) {
        md.kind = (sm->kind == SDK_MEMBER_CASE) ? TC_MEM_CASE
                : (sm->kind == SDK_MEMBER_VAR ? TC_MEM_VAR : TC_MEM_LET);
        const char *rt = sdk_str(sdk, sm->return_type_off);
        const char *pt = sdk_str(sdk, sm->param_types_off);
        if (sm->kind == SDK_MEMBER_CASE && pt && pt[0] != '\0') {
            md.param_count = 1;
            md.params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, 1);
            md.params[0].label = sv_from_cstr("_");
            md.params[0].type = tc_parse_sdk_type_sv(ctx, sv_from_cstr(pt), all_gens, nall);
            md.ret_type = owner_self_ty;
        } else {
            md.type = (rt && rt[0]) ? tc_parse_sdk_type_sv(ctx, sv_from_cstr(rt), all_gens, nall)
                                    : owner_self_ty;
            md.ret_type = md.type;
        }
        return md;
    }

    md.kind = (sm->kind == SDK_MEMBER_INIT) ? TC_MEM_INIT
            : (sm->kind == SDK_MEMBER_SUBSCRIPT ? TC_MEM_SUBSCRIPT : TC_MEM_FUNC);

    /* Split colon-separated labels and semicolon-separated param types */
    const char *lbls = sdk_str(sdk, sm->param_labels_off);
    const char *pts = sdk_str(sdk, sm->param_types_off);
    TcFuncParamInfo tmp[TC_MAX_ARGS];
    uint32_t np = 0;
    if (pts && pts[0] != '\0') {
        const char *lp = lbls ? lbls : "";
        const char *pp = pts;
        while (*pp && np < TC_MAX_ARGS) {
            const char *ps = pp;
            while (*pp && *pp != ';') pp++;
            StrView psv = tc_sv_trim(sv_make(ps, (uint32_t)(pp - ps)));
            if (*pp == ';') pp++;

            const char *ls = lp;
            while (*lp && *lp != ':') lp++;
            StrView lsv = sv_make(ls, (uint32_t)(lp - ls));
            if (*lp == ':') lp++;
            if (lsv.len == 0) lsv = sv_from_cstr("_");

            if (sv_eq_cstr(psv, "()")) continue;
            bool is_var = (psv.len > 3 && memcmp(psv.ptr + psv.len - 3, "...", 3) == 0);
            bool is_io = sv_starts_with_cstr(psv, "inout ");
            TcType *pty = tc_parse_sdk_type_sv(ctx, psv, all_gens, nall);
            memset(&tmp[np], 0, sizeof(tmp[np]));
            tmp[np].label = arena_copy_sv(&ctx->arena, lsv);
            tmp[np].type = pty;
            tmp[np].is_inout = is_io;
            tmp[np].is_variadic = is_var;
            tmp[np].facts = tc_param_facts_text(ctx, psv, pty, is_var);
            np++;
        }
        /* RSWK1 lacks explicit per-param default bits; mark trailing Optional params
         * as optional-defaultable with higher overload cost so exact matches always win. */
        for (int32_t i = (int32_t)np - 1; i >= 0; i--) {
            if (tmp[i].type && tmp[i].type->kind == TC_TY_OPTIONAL) {
                tmp[i].is_sdk_optional_default = true;
            } else {
                break;
            }
        }
    }
    if (np > 0) {
        md.params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, np);
        memcpy(md.params, tmp, sizeof(TcFuncParamInfo) * np);
        md.param_count = np;
    }

    if (md.kind == TC_MEM_INIT) {
        md.ret_type = md.is_failable_init ? tc_mk_opt(ctx, owner_self_ty) : owner_self_ty;
    } else {
        const char *rt = sdk_str(sdk, sm->return_type_off);
        md.ret_type = (rt && rt[0]) ? tc_parse_sdk_type_sv(ctx, sv_from_cstr(rt), all_gens, nall)
                                    : tc_mk_void(ctx);
    }
    return md;
}

static TcMemberDef read_v2_member(TcContext *ctx, const SdkV2Member *sm, uint32_t owner_td_idx, TcType *owner_self_ty);

/* Convert an RSWK2 SdkV2Member into a TcMemberDef (realloc-safe via owner_td_idx) */
TcMemberDef tc_sdk_v2_member_to_def(TcContext *ctx, const SdkV2Member *sm,
                                    uint32_t owner_td_idx,
                                    TcType *owner_self_ty) {
    uint32_t owner = owner_td_idx;
    const TcMemberDef *known = tc_read_member(ctx, sm, owner, owner_self_ty);
    if (known) return *known;
    TcMemberDef def = read_v2_member(ctx, sm, owner_td_idx, owner_self_ty);
    tc_keep_member(ctx, sm, owner, owner_self_ty, &def);
    return def;
}

static TcMemberDef read_v2_member(TcContext *ctx, const SdkV2Member *sm, uint32_t owner_td_idx, TcType *owner_self_ty) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    TcType *saved_self = ctx->sdk_self;
    ctx->sdk_self = owner_self_ty;
    ctx->table_member = sm;
    ctx->table_opaques = 0;
    TcMemberDef md;
    memset(&md, 0, sizeof(md));
    md.name = sv_from_cstr(sdk_v2_str(v2, sm->name_off));
    md.is_static = (sm->flags & (SDK_V2_MEM_FLAG_STATIC | SDK_V2_MEM_FLAG_CLASS_MEMBER)) != 0;
    md.is_mutating = (sm->flags & SDK_V2_MEM_FLAG_MUTATING) != 0;
    md.is_disfavored = (sm->flags & SDK_V2_MEM_FLAG_DISFAVORED) != 0;
    md.is_failable_init = (sm->flags & SDK_V2_MEM_FLAG_OPTIONAL_INIT) != 0;
    md.is_throws = (sm->flags & SDK_V2_MEM_FLAG_THROWING) != 0;
    md.is_async = (sm->flags & SDK_V2_MEM_FLAG_ASYNC) != 0;
    md.is_rethrows = (sm->flags & SDK_V2_MEM_FLAG_RETHROWS) != 0;
    /* The table omits setters for many properties, so a var may have one. */
    md.is_mutable = sm->kind == SDK_V2_MEMBER_VAR;
    md.setter_unknown = md.is_mutable && !(sm->flags & SDK_V2_MEM_FLAG_HAS_SETTER);
    md.is_from_sdk = true;
    md.origin = TC_ORIGIN_SDK;
    md.library = sm;
    md.owner_type_idx = owner_td_idx;

    TcGenParamInfo all_gens[32];
    uint32_t nall = 0;
    {
        const TcTypeDef *owner_td = &ctx->typedefs[owner_td_idx];
        for (uint32_t i = 0; i < owner_td->gen_param_count && nall < 32u; i++) {
            all_gens[nall++] = owner_td->gen_params[i];
        }
    }
    TcGenParamInfo *mem_gens = NULL;
    uint32_t nmg = 0;
    parse_sdk_generic_params(ctx, sdk_v2_str(v2, sm->generic_params_off), &mem_gens, &nmg);
    if (nmg > 0) {
        md.gen_params = mem_gens;
        md.gen_param_count = nmg;
        tc_place_gens(ctx, all_gens, nall, mem_gens, nmg);
        for (uint32_t i = 0; i < nmg && nall < 32u; i++) all_gens[nall++] = mem_gens[i];
    }

    if (sm->kind == SDK_V2_MEMBER_VAR || sm->kind == SDK_V2_MEMBER_LET || sm->kind == SDK_V2_MEMBER_CASE) {
        md.kind = (sm->kind == SDK_V2_MEMBER_CASE) ? TC_MEM_CASE
                : (sm->kind == SDK_V2_MEMBER_VAR ? TC_MEM_VAR : TC_MEM_LET);
        const char *rt = sdk_v2_str(v2, sm->return_type_off);
        const char *pt = sdk_v2_str(v2, sm->param_types_off);
        if (sm->kind == SDK_V2_MEMBER_CASE && pt && pt[0] != '\0') {
            md.param_count = 1;
            md.params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, 1);
            memset(&md.params[0], 0, sizeof(md.params[0]));
            md.params[0].label = sv_from_cstr("_");
            md.params[0].type = tc_parse_sdk_type_sv(ctx, sv_from_cstr(pt), all_gens, nall);
            md.ret_type = owner_self_ty;
        } else {
            md.type = (rt && rt[0]) ? tc_parse_sdk_type_sv(ctx, sv_from_cstr(rt), all_gens, nall)
                                    : owner_self_ty;
            md.ret_type = md.type;
        }
        ctx->sdk_self = saved_self;
        ctx->table_member = NULL;
        return md;
    }

    md.kind = (sm->kind == SDK_V2_MEMBER_INIT) ? TC_MEM_INIT
            : (sm->kind == SDK_V2_MEMBER_SUBSCRIPT ? TC_MEM_SUBSCRIPT : TC_MEM_FUNC);

    const char *lbls = sdk_v2_str(v2, sm->param_labels_off);
    const char *pts = sdk_v2_str(v2, sm->param_types_off);
    TcFuncParamInfo tmp[TC_MAX_ARGS];
    uint32_t np = 0;
    if (pts && pts[0] != '\0') {
        const char *lp = lbls ? lbls : "";
        const char *pp = pts;
        while (*pp && np < TC_MAX_ARGS) {
            const char *ps = pp;
            while (*pp && *pp != ';') pp++;
            StrView psv = tc_sv_trim(sv_make(ps, (uint32_t)(pp - ps)));
            if (*pp == ';') pp++;

            const char *ls = lp;
            while (*lp && *lp != ':') lp++;
            StrView lsv = sv_make(ls, (uint32_t)(lp - ls));
            if (*lp == ':') lp++;
            if (lsv.len == 0) lsv = sv_from_cstr("_");

            if (sv_eq_cstr(psv, "()")) continue;
            bool is_var = (psv.len > 3 && memcmp(psv.ptr + psv.len - 3, "...", 3) == 0);
            bool is_io = sv_starts_with_cstr(psv, "inout ");
            TcType *pty = tc_parse_sdk_type_sv(ctx, psv, all_gens, nall);
            memset(&tmp[np], 0, sizeof(tmp[np]));
            tmp[np].label = arena_copy_sv(&ctx->arena, lsv);
            tmp[np].type = pty;
            tmp[np].is_inout = is_io;
            tmp[np].is_variadic = is_var;
            tmp[np].facts = tc_param_facts_text(ctx, psv, pty, is_var);
            np++;
        }
        for (int32_t i = (int32_t)np - 1; i >= 0; i--) {
            if (tmp[i].type && tmp[i].type->kind == TC_TY_OPTIONAL) {
                tmp[i].is_sdk_optional_default = true;
            } else {
                break;
            }
        }
    }
    if (np > 0) {
        md.params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, np);
        memcpy(md.params, tmp, sizeof(TcFuncParamInfo) * np);
        md.param_count = np;
    }

    if (md.kind == TC_MEM_INIT) {
        md.ret_type = md.is_failable_init ? tc_mk_opt(ctx, owner_self_ty) : owner_self_ty;
    } else {
        StrView rt = split_result(ctx, sdk_v2_str(v2, sm->return_type_off), mem_gens, nmg);
        md.ret_type = rt.len ? tc_parse_sdk_type_sv(ctx, rt, all_gens, nall)
                                    : tc_mk_void(ctx);
    }
    ctx->sdk_self = saved_self;
    ctx->table_member = NULL;
    return md;
}

/* The imported modules and everything they export again. */
static void find_visible_modules(TcContext *ctx) {
    if (ctx->import_closure && ctx->import_closure_imports == tc_import_key(ctx)) return;
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    uint32_t total = v2->hdr->nmodules, n = 0;
    bool *seen = ARENA_ALLOC_N(&ctx->arena, bool, total + 1u);
    memset(seen, 0, total + 1u);
    uint32_t *list = ARENA_ALLOC_N(&ctx->arena, uint32_t, total + 1u);
    for (uint32_t i = 0; i < ctx->import_count; ++i)
        for (uint32_t m = 0; m < total; ++m)
            if (!seen[m] && sv_eq_cstr(ctx->imports[i], sdk_v2_str(v2, v2->modules[m].name_off))) seen[m] = true, list[n++] = m;
    /* The table lists what the Swift half of a module exports again. The headers of its C half
     * bring in the C library too, and with it the overloads its Swift half adds. */
    for (uint32_t m = 0; imports_c_module(ctx) && m < total; ++m)
        if (!seen[m] && !strcmp(sdk_v2_str(v2, v2->modules[m].name_off), "Darwin")) seen[m] = true, list[n++] = m;
    for (uint32_t i = 0; i < n; ++i) {
        const SdkV2Module *m = &v2->modules[list[i]];
        for (uint32_t k = 0; k < m->reexport_count && m->reexport_start + k < v2->hdr->nreexports; ++k) {
            uint32_t next = v2->reexports[m->reexport_start + k];
            if (next < total && !seen[next]) seen[next] = true, list[n++] = next;
        }
        /* Foundation's headers include those of Dispatch, so its Swift half is there as well. */
        for (uint32_t k = 0; !strcmp(sdk_v2_str(v2, m->name_off), "Foundation") && k < total; ++k)
            if (!seen[k] && !strcmp(sdk_v2_str(v2, v2->modules[k].name_off), "Dispatch")) seen[k] = true, list[n++] = k;
    }
    ctx->import_closure = list;
    ctx->import_closure_count = n;
    ctx->import_closure_imports = tc_import_key(ctx);
}

/* Whether a header can add an overload to the listed functions of this name. */
bool tc_header_may_overload(TcContext *ctx, const TcSpecCand *cands, uint32_t count, const char *name) {
    for (uint32_t i = 0; i < count; ++i)
        if (!cands[i].is_from_sdk || cands[i].owner_type_idx != TC_NO_INDEX || cands[i].is_member) return false;
    /* A function that takes a closure belongs to the Swift half. */
    for (uint32_t i = 0; i < count; ++i)
        for (uint32_t k = 0; k < cands[i].param_count; ++k)
            if (tc_resolve(ctx, cands[i].params[k].type)->kind == TC_TY_FUNC) return false;
    return count && (isalpha((unsigned char)name[0]) || name[0] == '_') && imports_c_module(ctx) &&
           looks_like_c_name(sv_from_cstr(name));
}

/* The class that a library class inherits from, by the class entry of its header. */
uint32_t tc_library_superclass(TcContext *ctx, uint32_t tid) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || tid >= ctx->typedef_count || !ctx->typedefs[tid].is_from_sdk) return TC_NO_INDEX;
    const SdkV2ObjcClass *cls = sdk_v2_find_objc_class(v2, tc_sv_to_cstr(&ctx->arena, ctx->typedefs[tid].name));
    const SdkV2ObjcClass *super = cls ? sdk_v2_objc_superclass(v2, cls) : NULL;
    if (!super) return TC_NO_INDEX;
    StrView name = sv_from_cstr(sdk_v2_str(v2, super->name_off));
    uint32_t found = tc_find_typedef_idx(ctx, name);
    return found != TC_NO_INDEX ? found : tc_sdk_find_and_register_type(ctx, sv_empty(), name);
}

struct TcStaticHome {
    StrView name, protocol;
    uint32_t imports;
    struct TcStaticHome *next;
};

/* The one visible protocol with a static member of this name, or nothing. The
 * table leaves out what a type parameter must conform to. A shorthand member
 * passed for it can only come from that protocol, so its name may tell. */
StrView tc_static_home(TcContext *ctx, StrView name) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    char text[128];
    StrView home = {0};
    if (!v2 || !name.len || name.len >= sizeof(text) || sv_eq_cstr(name, "init")) return home;
    for (uint32_t i = 0; i < ctx->typedef_count; ++i) {
        const TcTypeDef *td = &ctx->typedefs[i];
        if (td->kind != TC_NOM_PROTOCOL) continue;
        for (uint32_t k = 0; k < td->member_count; ++k) {
            if (!td->members[k].is_static || td->members[k].is_from_sdk || !sv_eq(td->members[k].name, name)) continue;
            if (home.len && !sv_eq(home, td->name)) return (StrView){0};
            home = td->name;
        }
    }
    struct TcStaticHome *memo = ctx->static_homes;
    while (memo && (memo->imports != tc_import_key(ctx) || !sv_eq(memo->name, name))) memo = memo->next;
    if (!memo) {
        memcpy(text, name.ptr, name.len);
        text[name.len] = '\0';
        find_visible_modules(ctx);
        StrView found = {0};
        bool several = false;
        for (uint32_t i = 0; i < v2->hdr->ntypes && !several; ++i) {
            if (v2->types[i].kind != SDK_V2_TYPE_PROTOCOL) continue;
            size_t count = 0;
            const SdkV2Member *m = sdk_v2_find_member_in_type(v2, i, text, &count);
            bool fixed = false, visible = false;
            for (size_t k = 0; k < count; ++k)
                fixed |= (m[k].flags & SDK_V2_MEM_FLAG_STATIC) && m[k].kind != SDK_V2_MEMBER_TYPEALIAS;
            for (uint32_t k = 0; fixed && k < ctx->import_closure_count; ++k)
                visible |= ctx->import_closure[k] == v2->types[i].mod_idx;
            if (!visible) continue;
            several = found.len != 0;
            found = sv_from_cstr(sdk_v2_str(v2, v2->types[i].name_off));
        }
        memo = ARENA_ALLOC(&ctx->arena, struct TcStaticHome);
        *memo = (struct TcStaticHome){.name = arena_copy_sv(&ctx->arena, name), .imports = tc_import_key(ctx),
                                     .protocol = several ? sv_from_cstr("?") : found, .next = ctx->static_homes};
        ctx->static_homes = memo;
    }
    if (!memo->protocol.len || !home.len || sv_eq(home, memo->protocol)) home = memo->protocol.len ? memo->protocol : home;
    else return (StrView){0};
    return sv_eq_cstr(home, "?") ? (StrView){0} : home;
}

/* The free functions of a name in every imported module. */
static uint32_t read_library_functions(TcContext *ctx, const char *name, TcSpecCand *out, uint32_t max_out) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    uint32_t n = 0;
    if (!v2 || !tc_sdk_declares_name(ctx, sv_from_cstr(name))) return 0;
    find_visible_modules(ctx);
    for (uint32_t m = 0; m < ctx->import_closure_count; ++m) {
        /* Overloads of one name can come from several modules. */
        const SdkV2Module *module = &v2->modules[ctx->import_closure[m]];
        size_t count = 0;
        const SdkV2Func *fs = sdk_v2_find_funcs(v2, sdk_v2_str(v2, module->name_off), name, &count);
        for (size_t k = 0; k < count && n < max_out; ++k) {
            const SdkV2Func *f = &fs[k];
            bool known = false;
            /* Several modules export the same one again. */
            for (uint32_t i = 0; i < n; ++i) known |= out[i].ref.library == f;
            if (known) continue;
            TcSpecCand c = {.debug_name = name, .is_from_sdk = true, .owner_type_idx = TC_NO_INDEX,
                            .is_disfavored = (f->flags & SDK_V2_MEM_FLAG_DISFAVORED) != 0,
                            .is_throws = (f->flags & SDK_V2_MEM_FLAG_THROWING) != 0,
                            .is_async = (f->flags & SDK_V2_MEM_FLAG_ASYNC) != 0,
                            .is_rethrows = (f->flags & SDK_V2_MEM_FLAG_RETHROWS) != 0};
            parse_sdk_generic_params(ctx, sdk_v2_str(v2, f->generic_params_off), &c.gen_params, &c.gen_param_count);
            c.is_generic = c.gen_param_count != 0;
            c.ref = (TcDeclRef){.kind = TC_REF_FUNC, .origin = TC_ORIGIN_SDK, .library = f,
                                .name = sv_from_cstr(sdk_v2_str(v2, f->name_off)),
                                .owner_module = sv_from_cstr(sdk_v2_str(v2, v2->modules[f->mod_idx].name_off)),
                                .is_throws = c.is_throws, .is_async = c.is_async};
            TcFuncParamInfo ps[TC_MAX_ARGS];
            const char *types = sdk_v2_str(v2, f->param_types_off), *labels = sdk_v2_str(v2, f->param_labels_off);
            while (types && *types && c.param_count < TC_MAX_ARGS) {
                size_t tl = strcspn(types, ";"), ll = labels ? strcspn(labels, ":") : 0;
                StrView type = tc_sv_trim(sv_make(types, (uint32_t)tl));
                StrView label = ll ? sv_make(labels, (uint32_t)ll) : sv_from_cstr("_");
                types += tl + (types[tl] != 0);
                if (labels) labels += ll + (labels[ll] != 0);
                /* An empty tuple stands for no parameters. */
                if (sv_eq_cstr(type, "()") && !*types && !c.param_count) break;
                ps[c.param_count++] = (TcFuncParamInfo){
                    .label = label, .type = tc_parse_sdk_type_sv(ctx, type, c.gen_params, c.gen_param_count),
                    .is_inout = sv_starts_with_cstr(type, "inout "),
                    .is_variadic = type.len > 3 && !memcmp(type.ptr + type.len - 3, "...", 3)};
                TcFuncParamInfo *p = &ps[c.param_count - 1u];
                p->facts = tc_param_facts_text(ctx, type, p->type, p->is_variadic);
            }
            if (c.param_count) {
                c.params = tc_alloc_params(ctx, c.param_count);
                memcpy(c.params, ps, sizeof(*ps) * c.param_count);
            }
            StrView ret = split_result(ctx, sdk_v2_str(v2, f->return_type_off), c.gen_params, c.gen_param_count);
            c.ret_type = ret.len ? tc_parse_sdk_type_sv(ctx, ret, c.gen_params, c.gen_param_count) : tc_mk_void(ctx);
            out[n++] = c;
        }
    }
    return n;
}

struct TcFuncsMemo {
    StrView name;
    uint32_t imports, count;
    TcSpecCand *cands;
    struct TcFuncsMemo *next;
};

/* The library's functions and free operators of a name. Reading their
 * signatures is slow, and every use of an operator asks for them. */
uint32_t tc_library_functions(TcContext *ctx, const char *name, TcSpecCand *out, uint32_t max_out) {
    if (!ctx->opts.sdk_v2 || ctx->opts.image) return 0; /* tc_lookup_funcs has them */
    StrView key = sv_from_cstr(name);
    struct TcFuncsMemo **slot = &ctx->funcs_memo[sv_hash(key) % 256u], *m = *slot;
    while (m && (m->imports != tc_import_key(ctx) || !sv_eq(m->name, key))) m = m->next;
    if (!m) {
        m = ARENA_ALLOC(&ctx->arena, struct TcFuncsMemo);
        m->name = arena_copy_sv(&ctx->arena, key);
        m->imports = tc_import_key(ctx);
        TcScratchMark mark = tc_scratch_mark(ctx);
        TcSpecCand *found = TC_SCRATCH_N(ctx, TcSpecCand, TC_MAX_OVERLOAD_CANDS);
        m->count = read_library_functions(ctx, tc_sv_to_cstr(&ctx->arena, key), found, TC_MAX_OVERLOAD_CANDS);
        m->cands = ARENA_ALLOC_N(&ctx->arena, TcSpecCand, m->count + 1u);
        memcpy(m->cands, found, sizeof(*found) * m->count);
        tc_scratch_release(ctx, mark);
        m->next = *slot;
        *slot = m;
    }
    uint32_t n = m->count < max_out ? m->count : max_out;
    memcpy(out, m->cands, sizeof(*out) * n);
    return n;
}

static TcType *any_hashable(TcContext *ctx) {
    uint32_t tid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Swift"), sv_from_cstr("AnyHashable"));
    return tid == TC_NO_INDEX ? tc_mk_error(ctx) : tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid);
}

/* The Swift value type that headers mean by a class such as NSCalendar: the
 * one of the same name without the prefix that bridges to this class. */
static TcType *bridged_value(TcContext *ctx, StrView name) {
    if (!sv_starts_with_cstr(name, "NS") || name.len < 4u) return NULL;
    StrView bare = sv_make(name.ptr + 2, name.len - 2u);
    uint32_t tid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Foundation"), bare);
    if (tid == TC_NO_INDEX || ctx->typedefs[tid].kind != TC_NOM_STRUCT || ctx->typedefs[tid].gen_param_count ||
        !ctx->typedefs[tid].is_from_sdk) return NULL;
    TcMemberDef bridge;
    if (!tc_collect_members_rec(ctx, tid, sv_from_cstr("_bridgeToObjectiveC"), false, true, &bridge, 1, 0) ||
        !bridge.ret_type) return NULL;
    TcType *cls = tc_resolve(ctx, bridge.ret_type);
    return cls->kind == TC_TY_NOMINAL && sv_eq(cls->as.nominal.name, name)
         ? tc_build_owner_self_type(ctx, &ctx->typedefs[tid], tid) : NULL;
}

/* Strip ObjC qualifiers/nullability and bridge common ObjC types to Swift types. */
/* Whether the library extends a type `A.B` that it does not declare in Swift and that has the C name
 * AB. The header gave it that name in Swift then, and the table does not say so. */
static bool renamed_into_type(TcContext *ctx, StrView name, uint32_t tid) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!v2 || name.len > 120u || tid == TC_NO_INDEX || !ctx->typedefs[tid].is_from_sdk) return false;
    char module[96], path[128];
    snprintf(module, sizeof(module), "%.*s", (int)ctx->typedefs[tid].module.len, ctx->typedefs[tid].module.ptr);
    for (uint32_t i = 1; i < name.len; ++i) {
        if (!isupper((unsigned char)name.ptr[i])) continue;
        snprintf(path, sizeof(path), "%.*s.%.*s", (int)i, name.ptr, (int)(name.len - i), name.ptr + i);
        const SdkV2Type *st = sdk_v2_find_type(v2, module, path);
        if (st && st->kind == SDK_V2_TYPE_STRUCT && !st->flags && st->objc_class_idx == SDK_V2_EMPTY_SLOT) return true;
    }
    return false;
}

static TcType *parse_objc_type_sv(TcContext *ctx, StrView raw, bool nullable_flag,
                                  TcType *owner_self_ty) {
    StrView s = tc_sv_trim(raw);
    bool is_nullable = nullable_flag;

    for (;;) {
        const char *prefixes[] = {
            "const ", "volatile ", "restrict ", "strong ", "weak ", "unsafe_unretained ",
            "__kindof ", "nullable ", "nonnull ", "_Nullable ", "_Nonnull ",
            "__nullable ", "__nonnull ", "out ", "in ", "inout ", "oneway ", "bycopy ", "byref "
        };
        bool stripped = false;
        for (size_t k = 0; k < sizeof(prefixes) / sizeof(prefixes[0]); k++) {
            if (sv_starts_with_cstr(s, prefixes[k])) {
                if (strstr(prefixes[k], "ullable")) is_nullable = true;
                size_t pl = strlen(prefixes[k]);
                s = tc_sv_trim(sv_make(s.ptr + pl, s.len - (uint32_t)pl));
                stripped = true;
                break;
            }
        }
        if (!stripped) break;
    }

    /* Strip trailing pointers/nullability */
    for (;;) {
        if (s.len > 0 && s.ptr[s.len - 1] == '*') {
            s = tc_sv_trim(sv_make(s.ptr, s.len - 1));
            continue;
        }
        if (s.len >= 9 && memcmp(s.ptr + s.len - 9, "_Nullable", 9) == 0) {
            is_nullable = true;
            s = tc_sv_trim(sv_make(s.ptr, s.len - 9));
            continue;
        }
        if (s.len >= 8 && memcmp(s.ptr + s.len - 8, "_Nonnull", 8) == 0) {
            s = tc_sv_trim(sv_make(s.ptr, s.len - 8));
            continue;
        }
        if (s.len >= 10 && memcmp(s.ptr + s.len - 10, "__nullable", 10) == 0) {
            is_nullable = true;
            s = tc_sv_trim(sv_make(s.ptr, s.len - 10));
            continue;
        }
        if (s.len >= 9 && memcmp(s.ptr + s.len - 9, "__nonnull", 9) == 0) {
            s = tc_sv_trim(sv_make(s.ptr, s.len - 9));
            continue;
        }
        break;
    }

    TcType *res = NULL;
    if (s.len == 0 || sv_eq_cstr(s, "void")) {
        return tc_mk_void(ctx);
    } else if (sv_eq_cstr(s, "instancetype")) {
        res = owner_self_ty ? owner_self_ty : tc_mk_error(ctx);
    } else if (sv_eq_cstr(s, "BOOL") || sv_eq_cstr(s, "bool")) {
        res = tc_mk_bool(ctx);
    } else if (sv_eq_cstr(s, "NSInteger") || sv_eq_cstr(s, "NSUInteger") || sv_eq_cstr(s, "long")) {
        /* The headers of the system count with Int. */
        res = tc_mk_int(ctx);
    } else if (sv_eq_cstr(s, "unsigned long")) {
        res = tc_mk_prim(ctx, TC_PRIM_UINT);
    } else if (sv_eq_cstr(s, "NSTimeInterval") || sv_eq_cstr(s, "double")) {
        res = tc_mk_double(ctx);
    } else if (sv_eq_cstr(s, "float")) {
        res = tc_mk_prim(ctx, TC_PRIM_FLOAT);
    } else if (sv_eq_cstr(s, "CGFloat")) {
        res = tc_mk_prim(ctx, TC_PRIM_CGFLOAT);
    } else if (sv_eq_cstr(s, "int") || sv_eq_cstr(s, "int32_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_INT32);
    } else if (sv_eq_cstr(s, "unsigned int") || sv_eq_cstr(s, "uint32_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_UINT32);
    } else if (sv_eq_cstr(s, "long long") || sv_eq_cstr(s, "int64_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_INT64);
    } else if (sv_eq_cstr(s, "unsigned long long") || sv_eq_cstr(s, "uint64_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_UINT64);
    } else if (sv_eq_cstr(s, "short") || sv_eq_cstr(s, "int16_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_INT16);
    } else if (sv_eq_cstr(s, "unsigned short") || sv_eq_cstr(s, "uint16_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_UINT16);
    } else if (sv_eq_cstr(s, "char") || sv_eq_cstr(s, "int8_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_INT8);
    } else if (sv_eq_cstr(s, "unsigned char") || sv_eq_cstr(s, "uint8_t")) {
        res = tc_mk_prim(ctx, TC_PRIM_UINT8);
    } else if (sv_eq_cstr(s, "NSString")) {
        res = tc_mk_string(ctx);
    } else if (sv_starts_with_cstr(s, "NSArray<") && s.ptr[s.len - 1] == '>') {
        StrView inner = tc_sv_trim(sv_make(s.ptr + 8, s.len - 9));
        res = tc_mk_array(ctx, parse_objc_type_sv(ctx, inner, false, owner_self_ty));
    } else if (sv_starts_with_cstr(s, "NSSet<") && s.ptr[s.len - 1] == '>') {
        StrView inner = tc_sv_trim(sv_make(s.ptr + 6, s.len - 7));
        res = tc_mk_set(ctx, parse_objc_type_sv(ctx, inner, false, owner_self_ty));
    } else if (sv_starts_with_cstr(s, "NSDictionary<") && s.ptr[s.len - 1] == '>') {
        StrView inner = tc_sv_trim(sv_make(s.ptr + 13, s.len - 14));
        int comma = tc_find_top_level_char(inner, ',');
        if (comma > 0) {
            StrView k = sv_make(inner.ptr, (uint32_t)comma);
            StrView v = sv_make(inner.ptr + comma + 1, inner.len - (uint32_t)comma - 1);
            res = tc_mk_dict(ctx, parse_objc_type_sv(ctx, k, false, owner_self_ty),
                             parse_objc_type_sv(ctx, v, false, owner_self_ty));
        } else {
            res = tc_mk_dict(ctx, any_hashable(ctx), tc_mk_any(ctx));
        }
    } else if (sv_eq_cstr(s, "id") || sv_starts_with_cstr(s, "id<") || sv_starts_with_cstr(s, "id <")) {
        res = tc_mk_any(ctx);
        const char *open = memchr(s.ptr, '<', s.len);
        if (open && s.ptr[s.len - 1] == '>') {
            StrView named = tc_sv_trim(sv_make(open + 1, (uint32_t)(s.ptr + s.len - open) - 2u));
            uint32_t tid = memchr(named.ptr, ',', named.len) ? TC_NO_INDEX
                         : tc_sdk_find_and_register_type(ctx, sv_empty(), named);
            res = tid != TC_NO_INDEX && ctx->typedefs[tid].kind == TC_NOM_PROTOCOL
                ? tc_apply_type_args(ctx, tid, NULL, 0) : tc_mk_unknown(ctx);
        }
    } else if (sv_eq_cstr(s, "NSArray")) {
        res = tc_mk_array(ctx, tc_mk_any(ctx));
    } else if (sv_eq_cstr(s, "NSDictionary")) {
        res = tc_mk_dict(ctx, any_hashable(ctx), tc_mk_any(ctx));
    } else if (sv_eq_cstr(s, "NSSet")) {
        res = tc_mk_set(ctx, any_hashable(ctx));
    } else if (sv_eq_cstr(s, "NSError")) {
        res = tc_error_existential(ctx);
    } else if ((res = bridged_value(ctx, s)) != NULL) {
        /* Foundation tells what the class is in Swift. */
    } else if (sv_eq_cstr(s, "NSURL")) {
        uint32_t uid = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Foundation"), sv_from_cstr("URL"));
        res = (uid != TC_NO_INDEX) ? tc_mk_nominal(ctx, sv_from_cstr("Foundation"), sv_from_cstr("URL"), NULL, 0, uid) : tc_mk_error(ctx);
    } else if (sv_eq_cstr(s, "NSData")) {
        uint32_t did = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Foundation"), sv_from_cstr("Data"));
        res = (did != TC_NO_INDEX) ? tc_mk_nominal(ctx, sv_from_cstr("Foundation"), sv_from_cstr("Data"), NULL, 0, did) : tc_mk_error(ctx);
    } else if (sv_eq_cstr(s, "NSDate")) {
        uint32_t did = tc_sdk_find_and_register_type(ctx, sv_from_cstr("Foundation"), sv_from_cstr("Date"));
        res = (did != TC_NO_INDEX) ? tc_mk_nominal(ctx, sv_from_cstr("Foundation"), sv_from_cstr("Date"), NULL, 0, did) : tc_mk_error(ctx);
    } else {
        /* Reject garbage macro fragments cleanly */
        bool valid_ident = (s.len > 0 && s.len < 96);
        for (uint32_t i = 0; i < s.len && valid_ident; i++) {
            char c = s.ptr[i];
            if (!(isalnum((unsigned char)c) || c == '_' || c == '.')) valid_ident = false;
        }
        if (!valid_ident) {
            return tc_mk_error(ctx);
        } else {
            TcPrimKind pk;
            if (tc_lookup_prim_kind(s, &pk)) {
                res = tc_mk_prim(ctx, pk);
            } else {
                uint32_t tid = tc_find_typedef_idx(ctx, s);
                if (tid == TC_NO_INDEX) tid = tc_sdk_find_and_register_type(ctx, sv_empty(), s);
                if (renamed_into_type(ctx, s, tid)) return tc_mk_unknown(ctx);
                if (tid != TC_NO_INDEX) {
                    res = tc_mk_nominal(ctx, ctx->typedefs[tid].module, s, NULL, 0, tid);
                } else {
                    return tc_mk_error(ctx);
                }
            }
        }
    }
    return is_nullable && res->kind != TC_TY_OPTIONAL ? tc_mk_opt(ctx, res) : res;
}

/* A Boolean property whose getter is named `isHidden` has that name. */
const char *tc_objc_prop_name(const SdkSwiftV2 *v2, const SdkV2ObjcProp *prop) {
    const char *name = sdk_v2_str(v2, prop->name_off);
    const char *getter = sdk_v2_str(v2, prop->getter_off);
    const char *type = sdk_v2_str(v2, prop->type_off);
    bool is_bool = type && (!strcmp(type, "BOOL") || !strcmp(type, "bool") || !strcmp(type, "Boolean"));
    return is_bool && getter && !strncmp(getter, "is", 2) && isupper((unsigned char)getter[2]) ? getter : name;
}

/* A class that gives a number both as a C int and as an NSInteger gives them other names for Swift,
 * where int is no usual type. The table has the names of the header, so the C name can mean either. */
static bool names_two_widths(TcContext *ctx, const char *type, uint32_t owner) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    const char *wide = !strcmp(type, "int") ? "NSInteger" : !strcmp(type, "unsigned int") ? "NSUInteger" : NULL;
    uint32_t index = owner < ctx->typedef_count ? ctx->typedefs[owner].sdk_v2_objc_idx : TC_NO_INDEX;
    if (!wide || index >= v2->hdr->nobjc_classes) return false;
    size_t count = 0;
    const SdkV2ObjcProp *all = sdk_v2_objc_class_props(v2, &v2->objc_classes[index], &count);
    for (size_t i = 0; i < count; ++i) {
        const char *other = sdk_v2_str(v2, all[i].type_off);
        if (other && !strcmp(other, wide)) return true;
    }
    return false;
}

bool tc_objc_prop_to_def(TcContext *ctx, const SdkV2ObjcProp *prop,
                         uint32_t owner_td_idx, TcType *owner_self_ty,
                         TcMemberDef *out) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    const char *pname = tc_objc_prop_name(v2, prop);
    const char *ptype = sdk_v2_str(v2, prop->type_off);
    if (!pname || !pname[0] || !ptype) return false;
    if (strstr(ptype, "#if") != NULL) return false;
    memset(out, 0, sizeof(*out));
    out->name = sv_from_cstr(pname);
    out->is_static = (prop->flags & SDK_V2_OBJC_PROP_CLASS) != 0;
    bool readonly = (prop->flags & SDK_V2_OBJC_PROP_READONLY) != 0;
    out->kind = readonly ? TC_MEM_LET : TC_MEM_VAR;
    out->is_mutable = !readonly;
    out->is_from_sdk = true;
    out->origin = TC_ORIGIN_OBJC_PROPERTY;
    out->library = prop;
    out->owner_type_idx = owner_td_idx;
    bool nullable = (prop->flags & SDK_V2_OBJC_PROP_NULLABLE) != 0;
    out->type = names_two_widths(ctx, ptype, owner_td_idx) ? tc_mk_unknown(ctx)
              : parse_objc_type_sv(ctx, sv_from_cstr(ptype), nullable, owner_self_ty);
    /* The table marks null_resettable, which gives a T!, like nullable. Both
     * can be read as a T? and only the first needs a setter. */
    if (nullable && !readonly && out->type->kind == TC_TY_OPTIONAL) out->type = tc_mk_iuo(ctx, out->type->as.inner);
    out->ret_type = out->type;
    return true;
}

static StrView objc_lowercase_leading_acronym(TcContext *ctx, StrView s) {
    if (s.len == 0 || !isupper((unsigned char)s.ptr[0])) return s;
    char *buf = (char *)arena_alloc(&ctx->arena, s.len + 1u, 1u);
    memcpy(buf, s.ptr, s.len);
    buf[s.len] = '\0';
    uint32_t i = 0;
    while (i < s.len && isupper((unsigned char)buf[i])) {
        /* Keep last uppercase letter if followed by lowercase (e.g. URLSession -> urlSession) */
        if (i > 0 && i + 1 < s.len && islower((unsigned char)buf[i + 1])) break;
        buf[i] = (char)tolower((unsigned char)buf[i]);
        i++;
    }
    return sv_make(buf, s.len);
}

bool tc_objc_sel_to_def(TcContext *ctx, const SdkV2ObjcSel *sel,
                        uint32_t owner_td_idx, TcType *owner_self_ty,
                        TcMemberDef *out) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    const char *sname = sdk_v2_str(v2, sel->name_off);
    const char *sig = sdk_v2_str(v2, sel->sig_off);
    if (!sname || !sname[0] || !sig) return false;
    if (strstr(sig, "#if") != NULL) return false;
    if (strncmp(sname, "TARGET_OS_", 10) == 0) return false;

    memset(out, 0, sizeof(*out));
    out->is_static = (sel->flags & SDK_V2_OBJC_SEL_CLASS) != 0;
    out->is_from_sdk = true;
    out->origin = TC_ORIGIN_OBJC_METHOD;
    out->library = sel;
    out->is_objc = true;
    out->owner_type_idx = owner_td_idx;

    bool is_init = (strcmp(sname, "init") == 0) ||
                   (strncmp(sname, "initWith", 8) == 0 && sname[8] != '\0');
    out->kind = is_init ? TC_MEM_INIT : TC_MEM_FUNC;

    /* Extract selector name before first ':' for method name */
    const char *first_colon = strchr(sname, ':');
    if (is_init) {
        out->name = sv_from_cstr("init");
        /* A null result reports failure, unless an error does. */
        const char *result = sdk_v2_str(v2, sel->ret_type_off);
        size_t length = strlen(sname);
        out->is_failable_init = result && (strstr(result, "nullable") || strstr(result, "_Nullable")) &&
                                !(length > 6u && !strcmp(sname + length - 6u, "error:"));
        out->ret_type = out->is_failable_init ? tc_mk_opt(ctx, owner_self_ty) : owner_self_ty;
    } else if (first_colon) {
        out->name = arena_copy_sv(&ctx->arena, sv_make(sname, (uint32_t)(first_colon - sname)));
        out->ret_type = parse_objc_type_sv(ctx, sv_from_cstr(sdk_v2_str(v2, sel->ret_type_off)),
                                           false, owner_self_ty);
    } else {
        out->name = sv_from_cstr(sname);
        out->ret_type = parse_objc_type_sv(ctx, sv_from_cstr(sdk_v2_str(v2, sel->ret_type_off)),
                                           false, owner_self_ty);
    }

    if (!first_colon) {
        return true;
    }

    /* Split selector parts and parse matching parameter types from sig (`part:(Type)`) */
    TcFuncParamInfo tmp[TC_MAX_ARGS];
    uint32_t np = 0;
    const char *sp = sname;
    const char *gp = sig;
    /* Skip leading `- (Ret)` or `+ (Ret)` */
    if (*gp == '-' || *gp == '+') {
        gp++;
        while (*gp && *gp != '(') gp++;
        if (*gp == '(') {
            int pd = 0;
            while (*gp) {
                if (*gp == '(') pd++;
                else if (*gp == ')') { pd--; if (pd == 0) { gp++; break; } }
                gp++;
            }
        }
    }
    while (*sp && np < TC_MAX_ARGS) {
        const char *c = strchr(sp, ':');
        if (!c) break;
        StrView raw_lbl = sv_make(sp, (uint32_t)(c - sp));
        sp = c + 1;

        /* Find `:(Type)` in sig */
        const char *sc = strchr(gp, ':');
        StrView ptype = sv_from_cstr("id");
        if (sc) {
            gp = sc + 1;
            while (*gp == ' ') gp++;
            if (*gp == '(') {
                gp++;
                const char *ts = gp;
                int pd = 1;
                while (*gp && pd > 0) {
                    if (*gp == '(') pd++;
                    else if (*gp == ')') pd--;
                    if (pd > 0) gp++;
                }
                ptype = tc_sv_trim(sv_make(ts, (uint32_t)(gp - ts)));
                if (*gp == ')') gp++;
            }
        }

        StrView lbl = sv_from_cstr("_");
        if (np == 0 && is_init && sv_starts_with_cstr(raw_lbl, "initWith")) {
            StrView rest = sv_make(raw_lbl.ptr + 8, raw_lbl.len - 8);
            lbl = objc_lowercase_leading_acronym(ctx, rest);
        } else if (np > 0 && raw_lbl.len > 0) {
            lbl = arena_copy_sv(&ctx->arena, raw_lbl);
        }
        memset(&tmp[np], 0, sizeof(tmp[np]));
        tmp[np].label = lbl;
        tmp[np].type = parse_objc_type_sv(ctx, ptype, false, owner_self_ty);
        np++;
    }
    if (np > 0) {
        out->params = ARENA_ALLOC_N(&ctx->arena, TcFuncParamInfo, np);
        memcpy(out->params, tmp, sizeof(TcFuncParamInfo) * np);
        out->param_count = np;
    }
    return true;
}

static bool table_index_add(uint32_t *list, uint32_t *count, uint32_t limit, uint32_t index) {
    for (uint32_t i = 0; i < *count; ++i) if (list[i] == index) return false;
    if (*count == limit) return false;
    list[(*count)++] = index;
    return true;
}

/* Table entries describing a type: its own declaration and a separate one
 * for extensions, which name their module again before a nested type. */
void tc_table_entries(TcContext *ctx, uint32_t index, uint32_t *list, uint32_t *count,
                      uint32_t limit) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    if (!table_index_add(list, count, limit, index)) return;
    const SdkV2Type *t = &v2->types[index];
    const char *full = sdk_v2_str(v2, t->full_name_off), *dot = strrchr(full, '.');
    const char *module = sdk_v2_type_module(v2, t);
    char twin[256];
    if (!dot || t->parent_type_idx == SDK_V2_EMPTY_SLOT) return;
    /* A type can be declared in an extension of a type of another module, as
     * String.Encoding is. Its members name the module that wrote it. */
    uint32_t by = t->member_count ? v2->members[t->member_start].mod_idx : t->mod_idx;
    const char *writer = by < v2->hdr->nmodules ? sdk_v2_str(v2, v2->modules[by].name_off) : module;
    for (unsigned i = 0; i < (strcmp(writer, module) ? 2u : 1u); ++i) {
        int n = snprintf(twin, sizeof(twin), "%.*s.%s%s", (int)(dot - full), full, i ? writer : module, dot);
        if (n <= 0 || (size_t)n >= sizeof(twin)) return;
        const SdkV2Type *ext = sdk_v2_find_type(v2, module, twin);
        if (ext) table_index_add(list, count, limit, (uint32_t)(ext - v2->types));
    }
}

/* Follow Swift.Collection and similar entries in a conformance list. */
static void table_parents(TcContext *ctx, uint32_t index, uint32_t *list, uint32_t *count,
                          uint32_t limit) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    const char *p = sdk_v2_str(v2, v2->types[index].conformances_off);
    while (*p) {
        const char *end = strchr(p, ',');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        char path[192];
        if (len && len < sizeof(path)) {
            memcpy(path, p, len);
            path[len] = '\0';
            char *angle = strchr(path, '<'), *dot = strchr(path, '.');
            if (angle) *angle = '\0';
            if (dot) {
                *dot = '\0';
                const SdkV2Type *t = sdk_v2_find_type(v2, path, dot + 1);
                if (t) tc_table_entries(ctx, (uint32_t)(t - v2->types), list, count, limit);
            }
        }
        p += len + (end != NULL);
    }
}

uint32_t tc_table_index_of(TcContext *ctx, uint32_t tid) {
    TcTypeDef *td = &ctx->typedefs[tid];
    if (!ctx->opts.sdk_v2) return TC_NO_INDEX;
    if (td->sdk_v2_type_idx != TC_NO_INDEX) return td->sdk_v2_type_idx;
    /* A class known by its header can have a Swift half, which makes NSObject Hashable. */
    bool header = td->is_from_sdk && td->sdk_v2_objc_idx != TC_NO_INDEX;
    if (!td->is_builtin && !header) return TC_NO_INDEX;
    if (!td->sdk_twin) {
        char name[128];
        td->sdk_twin = TC_NO_INDEX;
        if (td->name.len < sizeof(name)) {
            memcpy(name, td->name.ptr, td->name.len);
            name[td->name.len] = '\0';
            const char *module = !strcmp(name, "CGFloat") ? "CoreFoundation" : "Swift";
            if (!strcmp(name, "UnicodeScalar")) strcpy(name, "Unicode.Scalar");
            const SdkV2Type *t = sdk_v2_find_type(ctx->opts.sdk_v2, module, name);
            if (header) t = sdk_v2_find_type(ctx->opts.sdk_v2, tc_arena_printf(&ctx->arena, "%.*s", (int)td->module.len, td->module.ptr), name);
            if (!t) t = sdk_v2_find_type(ctx->opts.sdk_v2, "CoreGraphics", name);
            if (!t && header) t = sdk_v2_find_type(ctx->opts.sdk_v2, "ObjectiveC", name);
            if (t) td->sdk_twin = (uint32_t)(t - ctx->opts.sdk_v2->types) + 1u;
        }
    }
    return td->sdk_twin == TC_NO_INDEX ? TC_NO_INDEX : td->sdk_twin - 1u;
}

/* All table entries that can supply members or conformances of a type,
 * nearest first. A source type contributes its library protocols. */
static uint32_t find_table_closure(TcContext *ctx, uint32_t tid, uint32_t *list, uint32_t limit) {
    uint32_t count = 0;
    uint32_t own = tc_table_index_of(ctx, tid);
    if (own != TC_NO_INDEX) {
        tc_table_entries(ctx, own, list, &count, limit);
    } else {
        uint32_t queue[32] = {tid}, size = 1;
        for (uint32_t q = 0; q < size; ++q) {
            /* Every actor conforms to Actor, which it does not say. */
            uint32_t n = ctx->typedefs[queue[q]].inherit_count, actor = ctx->typedefs[queue[q]].kind == TC_NOM_ACTOR;
            for (uint32_t i = 0; i < n + actor; ++i) {
                StrView name = i < n ? ctx->typedefs[queue[q]].inherits[i] : sv_from_cstr("Actor");
                uint32_t parent = tc_find_typedef_idx(ctx, name);
                if (parent == TC_NO_INDEX) parent = tc_sdk_find_and_register_type(ctx, sv_empty(), name);
                if (parent == TC_NO_INDEX) continue;
                uint32_t entry = tc_table_index_of(ctx, parent);
                if (entry != TC_NO_INDEX) tc_table_entries(ctx, entry, list, &count, limit);
                /* Codable is a name for two protocols and has no entry of its own. */
                if (entry == TC_NO_INDEX || (ctx->typedefs[parent].is_builtin && ctx->typedefs[parent].inherit_count))
                    table_index_add(queue, &size, 32u, parent);
            }
        }
    }
    for (uint32_t i = 0; i < count; ++i) table_parents(ctx, list[i], list, &count, limit);
    return count;
}

/* Every lookup of a member asks for this list. That of a library type never changes. */
struct TcClosureMemo {
    uint32_t epoch, count, cap;
    uint32_t list[];
};

uint32_t tc_table_closure(TcContext *ctx, uint32_t tid, uint32_t *list, uint32_t limit) {
    if (!ctx->opts.sdk_v2 || tid >= ctx->typedef_count) return 0;
    bool fixed = tc_table_index_of(ctx, tid) != TC_NO_INDEX;
    struct TcClosureMemo *memo = ctx->typedefs[tid].closure;
    if (!memo || memo->epoch != (fixed ? UINT32_MAX : ctx->type_epoch)) {
        uint32_t all[128], n = find_table_closure(ctx, tid, all, 128u);
        if (!memo || memo->cap < n) {
            memo = arena_alloc(&ctx->arena, sizeof(*memo) + (n + 4u) * sizeof(*all), _Alignof(struct TcClosureMemo));
            memo->cap = n + 4u;
        }
        memo->count = n;
        memcpy(memo->list, all, n * sizeof(*all));
        /* The search itself can read types from the table. */
        memo->epoch = fixed ? UINT32_MAX : ctx->type_epoch;
        ctx->typedefs[tid].closure = memo;
    }
    uint32_t n = memo->count < limit ? memo->count : limit;
    memcpy(list, memo->list, n * sizeof(*list));
    return n;
}

/* The class of a header that a type is or inherits from. */
static uint32_t header_class(TcContext *ctx, uint32_t tid, unsigned depth) {
    if (tid >= ctx->typedef_count || ctx->typedefs[tid].kind == TC_NOM_PROTOCOL || depth > 16u) return TC_NO_INDEX;
    if (!ctx->typedefs[tid].ast_decl) return ctx->typedefs[tid].sdk_v2_objc_idx;
    if (ctx->typedefs[tid].kind != TC_NOM_CLASS || !ctx->typedefs[tid].inherit_count) return TC_NO_INDEX;
    StrView above = ctx->typedefs[tid].inherits[0];
    uint32_t parent = tc_find_typedef_idx(ctx, above);
    if (parent == TC_NO_INDEX) parent = tc_sdk_find_and_register_type(ctx, sv_empty(), above);
    return parent == tid ? TC_NO_INDEX : header_class(ctx, parent, depth + 1u);
}

/* A class of a header conforms to all that the Swift half of a class above it
 * says, up to NSObject, which is Hashable. */
static bool header_class_conforms(TcContext *ctx, uint32_t tid, StrView protocol) {
    const SdkSwiftV2 *v2 = ctx->opts.sdk_v2;
    uint32_t at = v2 ? header_class(ctx, tid, 0) : TC_NO_INDEX;
    for (unsigned depth = 0; at < (v2 ? v2->hdr->nobjc_classes : 0u) && depth < 32u; ++depth) {
        const SdkV2ObjcClass *cls = &v2->objc_classes[at];
        if (cls->flags & SDK_V2_OBJC_FLAG_PROTOCOL && strcmp(sdk_v2_str(v2, cls->name_off), "NSObject")) return false;
        const char *name = sdk_v2_str(v2, cls->name_off);
        const char *module = cls->mod_idx < v2->hdr->nmodules ? sdk_v2_str(v2, v2->modules[cls->mod_idx].name_off) : "";
        const SdkV2Type *half[2] = {sdk_v2_find_type(v2, module, name), sdk_v2_find_type(v2, "ObjectiveC", name)};
        uint32_t list[64], n = 0;
        for (unsigned h = 0; h < 2u; ++h) if (half[h]) tc_table_entries(ctx, (uint32_t)(half[h] - v2->types), list, &n, 64u);
        for (uint32_t i = 0; i < n; ++i) table_parents(ctx, list[i], list, &n, 64u);
        for (uint32_t i = 0; i < n; ++i) if (sv_eq_cstr(protocol, sdk_v2_str(v2, v2->types[list[i]].name_off))) return true;
        const char *super = objc_superclass(ctx, sv_from_cstr(name), sdk_v2_str(v2, cls->super_name_off));
        const SdkV2ObjcClass *above = super && *super ? sdk_v2_find_objc_class(v2, super) : NULL;
        if (above == cls) return false;
        if (above) { at = (uint32_t)(above - v2->objc_classes); continue; }
        /* The table lists no superclass for a class with type parameters. A real
         * root class is one that adopts the protocol NSObject itself. */
        return strcmp(name, "NSObject") && !strstr(sdk_v2_str(v2, cls->protocols_off), "NSObject") &&
               (sv_eq_cstr(protocol, "Equatable") || sv_eq_cstr(protocol, "Hashable"));
    }
    return false;
}

bool tc_table_conforms(TcContext *ctx, uint32_t tid, StrView protocol) {
    uint32_t list[128];
    uint32_t n = tc_table_closure(ctx, tid, list, 128u);
    for (uint32_t i = 0; i < n; ++i)
        if (sv_eq_cstr(protocol, sdk_v2_str(ctx->opts.sdk_v2, ctx->opts.sdk_v2->types[list[i]].name_off)))
            return true;
    if (header_class_conforms(ctx, tid, protocol)) return true;
    /* Nor does it say which types of a header are Sendable. NSObject is not. */
    if (ctx->opts.sdk_v2 && sv_eq_cstr(protocol, "Sendable")) {
        uint32_t cls = header_class(ctx, tid, 0), at = tc_table_index_of(ctx, tid);
        if (cls < ctx->opts.sdk_v2->hdr->nobjc_classes &&
            strcmp(sdk_v2_str(ctx->opts.sdk_v2, ctx->opts.sdk_v2->objc_classes[cls].name_off), "NSObject")) return true;
        if (at != TC_NO_INDEX && ctx->typedefs[tid].kind != TC_NOM_PROTOCOL &&
            (ctx->opts.sdk_v2->types[at].flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) &&
            strcmp(sdk_v2_str(ctx->opts.sdk_v2, ctx->opts.sdk_v2->types[at].name_off), "NSObject")) return true;
    }
    /* The table leaves out the conformances of types whose elements need not be
     * copyable. Such a type still lists the iterator that makes it a sequence. */
    uint32_t own = tc_table_index_of(ctx, tid);
    if (own == TC_NO_INDEX) return false;
    /* An enum of a header gets these from the import. An option set, which is not
     * Hashable, looks the same in the table. */
    const SdkV2Type *entry = &ctx->opts.sdk_v2->types[own];
    if (entry->kind == SDK_V2_TYPE_ENUM && (entry->flags & SDK_V2_TYPE_FLAG_FROM_C_HEADER) &&
        (sv_eq_cstr(protocol, "Equatable") || sv_eq_cstr(protocol, "Hashable") ||
         sv_eq_cstr(protocol, "RawRepresentable"))) return true;
    if (!sv_eq_cstr(protocol, "Sequence")) return false;
    size_t aliases = 0, makers = 0;
    const SdkV2Member *alias = sdk_v2_find_member_in_type(ctx->opts.sdk_v2, own, "Iterator", &aliases);
    const SdkV2Member *maker = sdk_v2_find_member_in_type(ctx->opts.sdk_v2, own, "makeIterator", &makers);
    return aliases && makers && alias->kind == SDK_V2_MEMBER_TYPEALIAS && maker->kind == SDK_V2_MEMBER_FUNC;
}

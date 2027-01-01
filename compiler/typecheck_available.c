#include "typecheck_internal.h"
#include "typecheck_image.h"
#include "avail_words.h"
#include "../sdk/target.h"

/* Which system a place in the program is sure to have, and which declarations are newer than that. An overload that the
 * place may not have is only taken if every other one is out of the question: that comes before all other rules. */

#define NEVER UINT32_MAX

/* ---- Reading ---- */

static bool is_letter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }

typedef struct Text { StrView all; uint32_t at; } Text;

static StrView word(Text *t) {
    const uint32_t start = t->at;
    while (t->at < t->all.len && (is_letter(t->all.ptr[t->at]) || (t->at > start && is_digit(t->all.ptr[t->at])))) t->at++;
    return sv_make(t->all.ptr + start, t->at - start);
}

/* "27", "27.4", "27.4.1" as major << 16 | minor << 8 | patch. */
static uint32_t version(Text *t) {
    uint32_t out = 0;
    for (int shift = 16; shift >= 0 && t->at < t->all.len && is_digit(t->all.ptr[t->at]); shift -= 8) {
        uint32_t part = 0;
        for (; t->at < t->all.len && is_digit(t->all.ptr[t->at]); t->at++) part = part * 10u + (uint32_t)(t->all.ptr[t->at] - '0');
        out |= part << shift;
        if (t->at < t->all.len && t->all.ptr[t->at] == '.') t->at++;
    }
    return out;
}

static void skip_text(Text *t) {
    for (t->at++; t->at < t->all.len && t->all.ptr[t->at] != '"'; t->at++) if (t->all.ptr[t->at] == '\\') t->at++;
    t->at++;
}

static bool skip_comment(Text *t) {
    if (t->at + 1 >= t->all.len || t->all.ptr[t->at] != '/') return false;
    if (t->all.ptr[t->at + 1] == '/') {
        for (t->at += 2; t->at < t->all.len && t->all.ptr[t->at] != '\n'; t->at++) {}
        return true;
    }
    if (t->all.ptr[t->at + 1] != '*') return false;
    uint32_t depth = 1;
    for (t->at += 2; t->at < t->all.len && depth; t->at++) {
        if (t->at + 1 < t->all.len && t->all.ptr[t->at] == '/' && t->all.ptr[t->at + 1] == '*') {
            depth++;
            t->at++;
        } else if (t->at + 1 < t->all.len && t->all.ptr[t->at] == '*' && t->all.ptr[t->at + 1] == '/') {
            depth--;
            t->at++;
        }
    }
    return true;
}

static bool is_ours(const TcContext *ctx, StrView name) {
    const SdkPlatform *p = sdk_platform(ctx->opts.platform);
    return p && (sv_eq_cstr(name, p->name) || (p->id == SDK_MACOS && sv_eq_cstr(name, "OSX")));
}

/* What `macOS 27, *`, `macOS, introduced: 27` or `*, unavailable` says about our platform. */
static uint32_t stated(const TcContext *ctx, StrView args) {
    Text t = {.all = args};
    bool ours = false, saw_family = false;
    uint32_t found = 0, family = 0;
    while (t.at < args.len) {
        if (skip_comment(&t)) continue;
        const char c = args.ptr[t.at];
        if (c == '"') { skip_text(&t); continue; }
        if (c == '*') ours = true;
        if (!is_letter(c)) {
            if (is_digit(c)) (void)version(&t);
            else t.at++;
            continue;
        }
        const StrView name = word(&t);
        while (t.at < args.len) {
            if (skip_comment(&t)) continue;
            const char s = args.ptr[t.at];
            if (s == ' ' || s == '\t' || s == '\n' || s == '\r' || s == ':') t.at++;
            else break;
        }
        const bool number = t.at < args.len && is_digit(args.ptr[t.at]);
        const bool labelled = sv_eq_cstr(name, "introduced");
        const bool is_family = avail_is_family(name);
        if (sv_eq_cstr(name, "unavailable")) {
            if (ours) return NEVER;
        } else if (number) {
            const uint32_t v = version(&t);
            if ((labelled ? ours : is_ours(ctx, name)) && v > found) found = v;
            else if ((labelled ? saw_family : is_family) && v > family) family = v;
        } else if (is_ours(ctx, name)) {
            ours = true;
        } else if (is_family) {
            saw_family = true;
        }
    }
    return found ? found : family;
}

static uint32_t of_attributes(const TcContext *ctx, const AstAttrList *attrs) {
    const AvailTarget target = {
        .platform = ctx->opts.platform,
        .min_os = ctx->opts.min_os,
        .language_mode = ctx->opts.language_mode ? ctx->opts.language_mode : 6u,
        .language_mode_minor = ctx->opts.language_mode ? ctx->opts.language_mode_minor : 0u,
    };
    Avail a;
    if (avail_of_attributes(attrs, &target, &a) && avail_is_gone(&a, &target)) return NEVER;
    uint32_t most = 0;
    for (uint32_t i = 0; i < attrs->count; ++i) {
        if (!sv_eq_cstr(attrs->items[i].name, "@available")) continue;
        const uint32_t v = stated(ctx, attrs->items[i].raw_args);
        if (v > most) most = v;
    }
    return most;
}

/* ---- Declarations of this module ---- */

static bool holds_members(const AstDecl *d) {
    return d->kind == DECL_STRUCT || d->kind == DECL_CLASS || d->kind == DECL_ENUM || d->kind == DECL_ACTOR ||
           d->kind == DECL_PROTOCOL || d->kind == DECL_EXTENSION;
}

static void note(TcContext *ctx, const TcNewer *n) {
    if (ctx->newer_count == ctx->newer_cap) {
        const uint32_t cap = ctx->newer_cap ? ctx->newer_cap * 2u : 16u;
        TcNewer *more = ARENA_ALLOC_N(&ctx->arena, TcNewer, cap);
        if (ctx->newer_count) memcpy(more, ctx->newer, sizeof(*more) * ctx->newer_count);
        ctx->newer = more;
        ctx->newer_cap = cap;
    }
    ctx->newer[ctx->newer_count++] = *n;
}

/* Declarations stand one behind the other, so each ends where the next one starts. */
static void note_all(TcContext *ctx, AstDecl *const *decls, uint32_t count, uint32_t file, uint32_t end, uint32_t around) {
    for (uint32_t i = 0; i < count; ++i) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        uint32_t stop = end;
        for (uint32_t k = i + 1u; k < count; ++k) if (decls[k]) { stop = decls[k]->loc.offset; break; }
        if (d->kind == DECL_IF_CONFIG) {
            for (uint32_t c = 0; c < d->as.if_config.clause_count; ++c) {
                const AstIfConfigClause *clause = &d->as.if_config.clauses[c];
                note_all(ctx, clause->decls, clause->decl_count, file,
                         c + 1u < d->as.if_config.clause_count ? clause[1].loc.offset : stop, around);
            }
            continue;
        }
        const uint32_t own = of_attributes(ctx, &d->attrs), here = own > around ? own : around;
        if (here > ctx->opts.min_os) note(ctx, &(TcNewer){d, file, d->loc.offset, stop, here});
        if (holds_members(d)) note_all(ctx, d->as.type_decl.members, d->as.type_decl.member_count, file, stop, here);
    }
}

void tc_note_newer(TcContext *ctx, const SourceFile *const *files, size_t count) {
    if (!ctx->opts.min_os) return;
    for (size_t i = 0; i < count; ++i)
        if (files[i]) note_all(ctx, files[i]->decls, files[i]->decl_count, (uint32_t)i, UINT32_MAX, 0);
}

/* ---- Places ---- */

void tc_note_condition(TcContext *ctx, const AstCondition *c) {
    const uint32_t v = ctx->opts.min_os ? stated(ctx, c->avail_text) : 0;
    if (v <= ctx->opts.min_os) return;
    /* Only `#available` has a `*`. `#unavailable` promises something to the branches behind it, and the newest of several
     * counts, also beside another condition; measured. */
    bool has_star = false;
    for (Text t = {.all = c->avail_text}; t.at < t.all.len;) {
        if (skip_comment(&t)) continue;
        if (t.all.ptr[t.at] == '*') { has_star = true; break; }
        t.at++;
    }
    uint32_t *promised = has_star ? &ctx->cur_scope->system : &ctx->cur_scope->otherwise;
    if (v > *promised) *promised = v;
}

void tc_note_body(TcContext *ctx, const AstDecl *d) {
    const uint32_t v = ctx->opts.min_os && d->attrs.count ? of_attributes(ctx, &d->attrs) : 0;
    if (v != NEVER && v > ctx->cur_scope->system) ctx->cur_scope->system = v;
}

/* With everything that it stands in. */
static uint32_t of_image(TcContext *ctx, SdkDeclId id) {
    uint32_t most = 0;
    SdkDecl d;
    for (; id != SDK_NONE && sdk_decl(ctx->opts.image, id, &d); id = d.parent) if (d.introduced > most) most = d.introduced;
    return most;
}

static uint32_t system_at(TcContext *ctx, SrcLoc loc) {
    uint32_t most = ctx->opts.min_os;
    for (const TcScope *s = ctx->cur_scope; s; s = s->parent) if (s->system > most) most = s->system;
    if (ctx->inside_decl) {
        const uint32_t v = of_image(ctx, ctx->inside_decl);
        return v > most ? v : most;
    }
    for (uint32_t i = 0; i < ctx->newer_count; ++i) {
        const TcNewer *n = &ctx->newer[i];
        if (n->file == ctx->cur_file && n->from <= loc.offset && loc.offset < n->to && n->system != NEVER && n->system > most)
            most = n->system;
    }
    return most;
}

uint32_t tc_system_of(TcContext *ctx, const TcSpecCand *c) {
    if (!ctx->opts.min_os) return 0;
    if (c->image_id) return of_image(ctx, c->image_id);
    const AstDecl *d = c->declaration;
    if (!d) return 0;
    for (uint32_t i = 0; i < ctx->newer_count; ++i) if (ctx->newer[i].decl == d) return ctx->newer[i].system;
    return d->attrs.count ? of_attributes(ctx, &d->attrs) : 0;
}

bool tc_is_missing(TcContext *ctx, uint32_t system, SrcLoc loc) {
    return system > ctx->opts.min_os && system > system_at(ctx, loc);
}

void tc_mark_newer(TcContext *ctx, TcSpecCand *cands, uint32_t count, SrcLoc loc) {
    if (!ctx->opts.min_os || count < 2) return;
    for (uint32_t i = 0; i < count; ++i)
        cands[i].may_be_missing = tc_is_missing(ctx, tc_system_of(ctx, &cands[i]), loc);
}

/* Negative if only `a` is sure to be there, zero if that does not tell them apart. */
int tc_compare_presence(const TcSpecCand *a, const TcSpecCand *b) {
    if (a->may_be_missing == b->may_be_missing) return 0;
    return a->may_be_missing ? 1 : -1;
}

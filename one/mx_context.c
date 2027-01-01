/*
 * mx_context.c: what a macro stands in. A plugin is told the declarations, accessors and closures around a use, from the
 * innermost to the outermost, each without its body, its members and its initial values: measured with the stock
 * compiler 6.4.4. What a macro has made is a text of its own, and nothing around the use is told for a use in it.
 */
#include "mx_in.h"

#include "desugar.h"

#include <stdlib.h>
#include <string.h>

typedef struct Scan {
    Arena *arena;
    const MxSource *source;
    ONE_VEC(MxContext) found;
} Scan;

static uint32_t token_at(const MxSource *s, uint32_t offset) { return mx_count_up_to(s->starts, s->token_count, offset) - 1; }
/* Where a place of the tree is in the text. */
static uint32_t placed(const MxSource *s, SrcLoc loc) { return loc.offset - s->base; }
static uint32_t offset_in(const MxSource *s, const char *at) { return (uint32_t)(at - s->text.ptr); }

static bool is_in(const MxSource *s, StrView piece) {
    return piece.len && piece.ptr >= s->text.ptr && piece.ptr + piece.len <= s->text.ptr + s->text.len;
}

/* From where the token `first` begins, with what it owns before it, to where the token `end` does. */
static StrView between(const MxSource *s, uint32_t first, uint32_t end) {
    const uint32_t from = first ? s->ends[first - 1] : 0, to = end ? s->ends[end - 1] : 0;
    return sv_make(s->text.ptr + from, to > from ? to - from : 0);
}

static StrView with_tail(Arena *arena, StrView s, const char *tail) {
    return sv_from_cstr(one_printf(arena, "%.*s%s", (int)s.len, s.ptr, tail));
}

/* `var a: Int = 1, b: Int { 2 }` without `= 1` and `{ 2 }`. */
static StrView without_values(Scan *k, uint32_t first, uint32_t end) {
    const MxSource *s = k->source;
    OneText t = {.arena = k->arena};
    uint32_t from = first;
    bool in_value = false;
    for (uint32_t i = first; i < end; i = s->pairs[i] > i ? s->pairs[i] + 1 : i + 1) {
        const uint32_t next = i + 1 < s->token_count ? s->starts[i + 1] : s->text.len;
        const bool equals = s->signs[i] == '=' && next - s->starts[i] >= 1 && s->ends[i] > s->starts[i] &&
                            s->text.ptr[s->starts[i] + 1] != '=';
        if (!in_value && (equals || s->signs[i] == '{')) {
            one_text_sv(&t, between(s, from, i));
            in_value = true;
        } else if (in_value && s->signs[i] == ',') {
            from = i;
            in_value = false;
        }
    }
    if (!in_value) one_text_sv(&t, between(s, from, end));
    return sv_make(t.items ? t.items : "", t.count);
}

static void add(Scan *k, uint32_t from, uint32_t to, const char *kind, StrView shown) {
    *ONE_PUSH(k->arena, &k->found) = (MxContext){.from = from, .to = to, .kind = kind, .shown = shown};
}

static void add_accessors(Scan *k, const AstAccessor *accessors, uint32_t count) {
    const MxSource *s = k->source;
    for (uint32_t i = 0; i < count; i++) {
        const AstAccessor *a = &accessors[i];
        if (!a->loc.line || !a->body_end.line || s->text.ptr[placed(s, a->loc)] == '{') continue;
        const uint32_t close = token_at(s, placed(s, a->body_end));
        add(k, placed(s, a->loc), s->starts[close] + 1, "accessor", between(s, token_at(s, placed(s, a->loc)), s->pairs[close]));
    }
}

static DsWalk note_decl(void *ctx, AstDecl **slot, const DsScope *scope) {
    Scan *k = ctx;
    const AstDecl *d = *slot;
    const MxSource *s = k->source;
    (void)scope;
    if (!is_in(s, d->text)) return DS_GO;
    const uint32_t from = offset_in(s, d->text.ptr), to = from + d->text.len;
    const uint32_t first = token_at(s, from), end = token_at(s, to - 1) + 1;
    const bool has_body = s->signs[end - 1] == '}';
    const uint32_t body = has_body ? s->pairs[end - 1] : end;
    switch (d->kind) {
        case DECL_STRUCT: case DECL_CLASS: case DECL_ACTOR: case DECL_ENUM: case DECL_PROTOCOL: case DECL_EXTENSION:
            add(k, from, to, "declaration", with_tail(k->arena, between(s, first, body), "{}"));
            break;
        case DECL_FUNC: case DECL_INIT: case DECL_DEINIT: case DECL_SUBSCRIPT:
            add(k, from, to, "declaration", between(s, first, body));
            add_accessors(k, d->as.func_decl.accessors, d->as.func_decl.accessor_count);
            break;
        case DECL_VAR: case DECL_LET:
            add(k, from, to, "declaration", without_values(k, first, end));
            for (uint32_t i = 0; i < d->as.var_decl.binding_count; i++) {
                add_accessors(k, d->as.var_decl.bindings[i].accessors, d->as.var_decl.bindings[i].accessor_count);
            }
            break;
        default: break;
    }
    return DS_GO;
}

/* `{ (a: Int) -> Int in }` */
static DsWalk note_expr(void *ctx, AstExpr **slot, const DsScope *scope) {
    Scan *k = ctx;
    const AstExpr *e = *slot;
    const MxSource *s = k->source;
    (void)scope;
    if (e->kind != EXPR_CLOSURE || !e->as.closure.body_end.line) return DS_GO;
    const uint32_t close = token_at(s, placed(s, e->as.closure.body_end)), open = s->pairs[close];
    if (open == close) return DS_GO;
    uint32_t in = open + 1;
    while (in < close && !(s->ends[in] >= s->starts[in] + 2 && !strncmp(s->text.ptr + s->starts[in], "in", 2) && s->signs[in] == 'i' &&
                           (s->starts[in] + 2 == s->text.len || !strchr("_abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
                                                                        s->text.ptr[s->starts[in] + 2])))) {
        in = s->pairs[in] > in ? s->pairs[in] + 1 : in + 1;
    }
    const AstExpr *c = e;
    const bool signature = c->as.closure.param_count || c->as.closure.capture_count || c->as.closure.ret_type ||
                           c->as.closure.attrs.count || c->as.closure.is_async || c->as.closure.is_throws;
    const StrView head = between(s, open, signature && in < close ? in + 1 : open + 1);
    /* What the closing brace owns before it stays. */
    const uint32_t before = s->ends[close - 1];
    const char *tail = one_printf(k->arena, "%.*s}", (int)(s->starts[close] - before), s->text.ptr + before);
    add(k, s->starts[open], s->starts[close] + 1, "expression", with_tail(k->arena, head, tail));
    return DS_GO;
}

static int by_place(const void *a, const void *b) {
    const MxContext *x = a, *y = b;
    if (x->from != y->from) return x->from < y->from ? -1 : 1;
    return x->to == y->to ? 0 : x->to > y->to ? -1 : 1;
}

void mx_text_contexts(MxTexts *t, MxSource *s, SourceFile *tree, uint32_t before) {
    s->base = before;
    Scan k = {.arena = mx_texts_arena(t), .source = s};
    ds_walk_file(&(DsVisitor){.ctx = &k, .decl = note_decl, .expr = note_expr}, tree);
    if (k.found.count) qsort(k.found.items, k.found.count, sizeof(*k.found.items), by_place);
    uint32_t around = UINT32_MAX;
    for (uint32_t i = 0; i < k.found.count; i++) {
        while (around != UINT32_MAX && k.found.items[around].to <= k.found.items[i].from) around = k.found.items[around].parent;
        k.found.items[i].parent = around;
        around = i;
    }
    s->contexts = k.found.items;
    s->context_count = k.found.count;
}

const MxContext *mx_context_of(const MxSource *s, StrView piece) {
    const uint32_t from = offset_in(s, piece.ptr), to = from + piece.len;
    uint32_t low = 0, high = s->context_count;
    while (low < high) {
        const uint32_t mid = low + (high - low) / 2;
        if (s->contexts[mid].from <= from) low = mid + 1;
        else high = mid;
    }
    for (uint32_t i = low ? low - 1 : UINT32_MAX; i != UINT32_MAX; i = s->contexts[i].parent) {
        const MxContext *c = &s->contexts[i];
        if (c->to >= to && !(c->from == from && c->to == to)) return c;
    }
    return NULL;
}

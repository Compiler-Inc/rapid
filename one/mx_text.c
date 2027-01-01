/*
 * mx_text.c: which blanks and comments belong to a piece of source, and where it begins. A plugin sees every node with
 * them, and what it copies carries them along, so they have to be those that the stock compiler sends: a token owns
 * everything behind it up to the end of its line, and everything before it that the token before does not own.
 */
#include "mx_in.h"

#include "lexer.h"

#include <string.h>

/* Texts lie anywhere in memory; each is entered for all the pages that it touches. */
#define PAGE_BITS 12u
typedef struct Entry Entry;
struct Entry {
    const MxSource *source;
    const Entry *next;
};
typedef struct Slot {
    uintptr_t page;                    /* 0: free */
    const Entry *first;
} Slot;
struct MxTexts {
    Arena *arena;
    Slot *slots;
    uint32_t count, cap;               /* cap: a power of two */
};

MxTexts *mx_texts_new(Arena *arena) {
    MxTexts *t = ONE_NEW(arena, MxTexts);
    t->arena = arena;
    t->cap = 64;
    t->slots = ONE_NEW_N(arena, Slot, t->cap);
    return t;
}

Arena *mx_texts_arena(const MxTexts *t) { return t->arena; }

static Slot *slot_of(const MxTexts *t, uintptr_t page) {
    uint32_t i = (uint32_t)((page * UINT64_C(0x9e3779b97f4a7c15)) >> 32) & (t->cap - 1);
    while (t->slots[i].page && t->slots[i].page != page) i = (i + 1) & (t->cap - 1);
    return &t->slots[i];
}

static void grow(MxTexts *t) {
    const Slot *old = t->slots;
    const uint32_t old_cap = t->cap;
    t->cap *= 2;
    t->slots = ONE_NEW_N(t->arena, Slot, t->cap);
    for (uint32_t i = 0; i < old_cap; i++) {
        if (old[i].page) *slot_of(t, old[i].page) = old[i];
    }
}

static void enter_page(MxTexts *t, uintptr_t page, const MxSource *s) {
    if (2 * (t->count + 1) > t->cap) grow(t);
    Slot *slot = slot_of(t, page);
    t->count += !slot->page;
    slot->page = page;
    Entry *e = ONE_NEW(t->arena, Entry);
    *e = (Entry){s, slot->first};
    slot->first = e;
}

/* Up to the end of the line, or to the next token on it. */
static uint32_t behind(StrView text, uint32_t at) {
    while (at < text.len) {
        const char c = text.ptr[at], next = at + 1 < text.len ? text.ptr[at + 1] : '\0';
        if (c == ' ' || c == '\t') {
            at++;
        } else if (c == '/' && next == '/') {
            while (at < text.len && text.ptr[at] != '\n' && text.ptr[at] != '\r') at++;
        } else if (c == '/' && next == '*') {
            uint32_t depth = 0;
            do {
                const bool opens = text.ptr[at] == '/' && at + 1 < text.len && text.ptr[at + 1] == '*';
                const bool closes = text.ptr[at] == '*' && at + 1 < text.len && text.ptr[at + 1] == '/';
                depth = depth + opens - closes;
                at += opens || closes ? 2 : 1;
            } while (depth && at < text.len);
        } else {
            break;
        }
    }
    return at;
}

/* Brackets that do not match stay their own pairs; such a text did not parse anyway. */
static uint32_t *match_brackets(Arena *arena, const char *signs, uint32_t count) {
    uint32_t *pairs = ONE_NEW_N(arena, uint32_t, count + 1), *open = ONE_NEW_N(arena, uint32_t, count + 1), depth = 0;
    for (uint32_t i = 0; i < count; i++) {
        pairs[i] = i;
        if (strchr("([{", signs[i])) open[depth++] = i;
        if (!strchr(")]}", signs[i]) || !depth) continue;
        const char opening = signs[open[--depth]];
        if (signs[i] != (opening == '(' ? ')' : opening == '[' ? ']' : '}')) continue;
        pairs[i] = open[depth];
        pairs[open[depth]] = i;
    }
    return pairs;
}

MxSource *mx_text_add(MxTexts *t, StrView text, const char *name, const char *id, const MxUse *use) {
    MxSource *s = ONE_NEW(t->arena, MxSource);
    ONE_VEC(uint32_t) starts = {0}, ends = {0}, lines = {0};
    ONE_VEC(char) signs = {0};
    Lexer lexer;
    lexer_init(&lexer, text.ptr, text.len);
    for (Token token = lexer_next(&lexer); token.kind != TOK_EOF; token = lexer_next(&lexer)) {
        const bool piece_of_string = token.kind == TOK_STRING_MID || token.kind == TOK_STRING_TAIL;
        *ONE_PUSH(t->arena, &starts) = token.start;
        *ONE_PUSH(t->arena, &ends) = behind(text, token.start + token.len);
        *ONE_PUSH(t->arena, &signs) = piece_of_string || !token.len ? '"' : text.ptr[token.start];
    }
    *ONE_PUSH(t->arena, &lines) = 0;
    for (uint32_t i = 0; i < text.len; i++) {
        if (text.ptr[i] == '\n') *ONE_PUSH(t->arena, &lines) = i + 1;
    }
    *s = (MxSource){.text = text, .name = name, .id = id, .starts = starts.items, .ends = ends.items, .signs = signs.items,
                    .pairs = match_brackets(t->arena, signs.items, signs.count), .lines = lines.items,
                    .token_count = ends.count, .line_count = lines.count};
    if (use) {
        s->use = mx_loc(t, use->piece);
        if (use->column) s->use.col = use->column;
        s->macro = use->macro;
        s->role = (uint8_t)use->role;
        s->outer = mx_text_of(t, use->piece);
    }
    const uintptr_t first = (uintptr_t)text.ptr >> PAGE_BITS, last = ((uintptr_t)text.ptr + text.len) >> PAGE_BITS;
    for (uintptr_t page = first; page <= last; page++) enter_page(t, page, s);
    return s;
}

const MxSource *mx_text_of(const MxTexts *t, StrView piece) {
    if (!piece.len) return NULL;
    for (const Entry *e = slot_of(t, (uintptr_t)piece.ptr >> PAGE_BITS)->first; e; e = e->next) {
        const uintptr_t from = (uintptr_t)e->source->text.ptr, at = (uintptr_t)piece.ptr;
        if (at >= from && at + piece.len <= from + e->source->text.len) return e->source;
    }
    return NULL;
}

static SrcLoc place_in(const MxSource *s, StrView piece) {
    const uint32_t at = (uint32_t)(piece.ptr - s->text.ptr), line = mx_count_up_to(s->lines, s->line_count, at);
    return (SrcLoc){.offset = at, .len = piece.len, .line = line, .col = at - s->lines[line - 1] + 1};
}

SrcLoc mx_loc(const MxTexts *t, StrView piece) {
    const MxSource *s = mx_text_of(t, piece);
    if (!s || s->use.line) return s ? s->use : one_no_loc();
    return place_in(s, piece);
}

SrcLoc mx_loc_in_body(const MxTexts *t, StrView piece) {
    const MxSource *s = mx_text_of(t, piece);
    return s && s->use.line && s->role == MX_BODY ? place_in(s, piece) : one_no_loc();
}

StrView mx_whole(const MxSource *s, StrView piece) {
    const uint32_t from = (uint32_t)(piece.ptr - s->text.ptr);
    const uint32_t before = mx_count_up_to(s->ends, s->token_count, from);
    const uint32_t start = before ? s->ends[before - 1] : 0;
    return sv_make(s->text.ptr + start, behind(s->text, from + piece.len) - start);
}

void mx_put_location(OneText *t, const MxSource *s, StrView piece) {
    const uint32_t at = s ? (uint32_t)(piece.ptr - s->text.ptr) : 0;
    const uint32_t line = s ? mx_count_up_to(s->lines, s->line_count, at) : 0;
    one_text(t, "\"location\":{\"column\":%u,\"fileID\":", s ? at - s->lines[line - 1] + 1 : 0);
    mx_put_string(t, sv_from_cstr(s ? s->id : ""));
    one_text(t, ",\"fileName\":");
    mx_put_string(t, sv_from_cstr(s ? s->name : ""));
    one_text(t, ",\"line\":%u,\"offset\":%u}", line, at);
}

SrcLoc mx_loc_behind(const MxTexts *t, StrView piece) {
    return mx_loc(t, sv_make(piece.ptr + piece.len, 0));
}

void mx_text_rename(const MxTexts *t, StrView piece, const char *name) {
    const MxSource *top = mx_text_of(t, piece);
    const uint32_t len = (uint32_t)strlen(name);
    for (uint32_t i = 0; top && i < t->cap; i++) {
        for (const Entry *e = t->slots[i].first; e; e = e->next) {
            const MxSource *s = e->source;
            while (s && s != top) s = s->outer;
            const StrView text = e->source->text;
            if (!s || (uintptr_t)text.ptr >> PAGE_BITS != t->slots[i].page) continue;      /* one of its pages is enough */
            char *bytes = (char *)(uintptr_t)text.ptr;                                      /* mx_expand_use made it */
            for (uint32_t k = 0; k + len <= text.len; k++) {
                if (bytes[k] == name[0] && !memcmp(bytes + k, name, len)) bytes[k + len - 1] = '_';
            }
        }
    }
}

const char *mx_expansion_of(const MxTexts *t, StrView piece) {
    static const char k_front[] = "@__swiftmacro_", k_end[] = ".swift";
    const MxSource *s = mx_text_of(t, piece);
    if (!s || !s->use.line) return NULL;
    const size_t front = sizeof(k_front) - 1, length = strlen(s->name) - front - (sizeof(k_end) - 1);
    return arena_copy_bytes(t->arena, s->name + front, length);
}

bool mx_is_inside(const MxTexts *t, StrView piece, const Dcl *macro) {
    for (const MxSource *s = mx_text_of(t, piece); s; s = s->outer) {
        if (s->macro == macro) return true;
    }
    return false;
}

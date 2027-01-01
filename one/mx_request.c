/*
 * mx_request.c: the question to a plugin about one use of a macro. Every member was compared with what the stock compiler
 * 6.4.4 sends: tests/one/mx.
 */
#include "mx_in.h"

#include <string.h>

const char *const mx_role_names[MX_ROLE_COUNT] = {
    [MX_EXPRESSION] = "expression", [MX_DECLARATION] = "declaration", [MX_ACCESSOR] = "accessor", [MX_MEMBER] = "member",
    [MX_MEMBER_ATTRIBUTE] = "memberAttribute", [MX_PEER] = "peer", [MX_EXTENSION] = "extension", [MX_BODY] = "body",
};

/* `"what":{"kind":...,"location":...,"source":...}` */
static void put_syntax(OneText *t, const char *what, const char *kind, const MxSource *s, StrView piece) {
    one_text(t, "%s\"%s\":", what[0] ? "," : "", what);
    one_text(t, "{\"kind\":\"%s\",", kind);
    mx_put_location(t, s, piece);
    one_text(t, ",\"source\":");
    mx_put_string(t, piece);
    one_text(t, "}");
}

static bool is_name_byte(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || (c & 0x80);
}

/* The name behind `#` or `@`; of an attribute with the blanks behind it, which the stock compiler does not take away. */
static StrView name_in(const MxUse *u, StrView whole) {
    uint32_t from = 1, to;
    const char *end = whole.ptr + whole.len;
    for (to = from; to < u->piece.len && (is_name_byte(u->piece.ptr[to]) || u->piece.ptr[to] == '.'); to++) {
        if (u->piece.ptr[to] == '.') from = to + 1;
    }
    const char *stop = u->piece.ptr + to;
    if (u->role >= MX_ACCESSOR && to == u->piece.len) stop = end;
    return sv_make(u->piece.ptr + from, (uint32_t)(stop - u->piece.ptr - from));
}

static void put_context(OneText *t, const MxSource *s, StrView piece) {
    bool more = false;
    one_text(t, ",\"lexicalContext\":[");
    for (const MxContext *c = mx_context_of(s, piece); c; c = c->parent == UINT32_MAX ? NULL : &s->contexts[c->parent]) {
        one_text(t, "%s{\"kind\":\"%s\",", more ? "," : "", c->kind);
        mx_put_location(t, NULL, c->shown);
        one_text(t, ",\"source\":");
        mx_put_string(t, c->shown);
        one_text(t, "}");
        more = true;
    }
    one_text(t, "]");
}

static void put_text(OneText *t, const char *what, const char *kind, const char *text) {
    if (text) put_syntax(t, what, kind, NULL, sv_from_cstr(text));
}

const char *mx_request(Arena *arena, const MxTexts *texts, const MxUse *u, const char *configuration, const char **why) {
    const bool freestanding = u->role == MX_EXPRESSION || u->role == MX_DECLARATION;
    const MxSource *s = mx_text_of(texts, u->piece), *around = mx_text_of(texts, u->decl);
    const MxSource *parent = mx_text_of(texts, u->parent);
    if (!s || (!freestanding && !around) || (u->role == MX_MEMBER_ATTRIBUTE && !parent)) {
        *why = "a macro of a plugin is used in code that the compiler has made, which has no source text";
        return NULL;
    }
    OneText t = {.arena = arena};
    const StrView whole = mx_whole(s, u->piece);
    one_text(&t, "{\"%s\":{\"macro\":{\"moduleName\":", freestanding ? "expandFreestandingMacro" : "expandAttachedMacro");
    mx_put_string(&t, u->module);
    one_text(&t, ",\"name\":");
    mx_put_string(&t, name_in(u, whole));
    one_text(&t, ",\"typeName\":");
    mx_put_string(&t, u->type);
    one_text(&t, "},\"macroRole\":\"%s\",\"discriminator\":", mx_role_names[u->role]);
    mx_put_string(&t, sv_from_cstr(u->discriminator));
    if (freestanding) {
        put_syntax(&t, "syntax", mx_role_names[u->role], s, u->whole.len ? mx_whole(s, u->whole) : whole);
        put_context(&t, s, u->piece);
    } else {
        put_syntax(&t, "attributeSyntax", "attribute", s, whole);
        put_syntax(&t, "declSyntax", "declaration", around, mx_whole(around, u->decl));
        if (parent) put_syntax(&t, "parentDeclSyntax", "declaration", parent, mx_whole(parent, u->parent));
        put_text(&t, "extendedTypeSyntax", "type", u->extended);
        if (u->conformances) {
            put_text(&t, "conformanceListSyntax", "declaration", one_printf(arena, "struct Placeholder: %s {}", u->conformances));
        }
        put_context(&t, around, u->decl);
    }
    one_text(&t, ",\"staticBuildConfiguration\":");
    mx_put_string(&t, sv_from_cstr(configuration));
    one_text(&t, "}}");
    return t.items;
}

/* `#Playground("name") { ... }`: a function with the statements, and a record of it that the library finds in the object
 * file. The record has the line and column of the use. The function starts with a call that has the distance in bytes
 * from the use to its first statement. */

#include "desugar_macro.h"
#include <string.h>

/* The name with which the library finds the record by the names of types. */
#define CONTAINER "__\xF0\x9F\x9F\xA1$PlaygroundContentRecordContainer"
#define HIDDEN(what, library) \
    "@available(*, deprecated, message: \"This " what " is an implementation detail of the " library " library. " \
    "Do not use it directly.\")\n"

static bool is_in(AstDecl *const *decls, uint32_t count, const AstExpr *use) {
    for (uint32_t i = 0; i < count; i++) {
        const AstDecl *d = decls[i];
        if (!d) continue;
        if (d->kind == DECL_POUND_EXPR && d->as.pound_decl.expr == use) return true;
        for (uint32_t j = 0; d->kind == DECL_IF_CONFIG && j < d->as.if_config.clause_count; j++) {
            if (is_in(d->as.if_config.clauses[j].decls, d->as.if_config.clauses[j].decl_count, use)) return true;
        }
    }
    return false;
}

bool mac_is_file_member(const Mac *m, const AstExpr *use) { return is_in(m->sf->decls, m->sf->decl_count, use); }

/* `#line` is a value by now, and the text that the reference compiler's macro moves has another one. Other macros in the
 * text would expand at another place. */
static bool has_pound(const Mac *m, uint32_t from, uint32_t end) {
    for (uint32_t i = from; i < end; i++) {
        if (m->tokens[i].kind != TOK_HASH_IDENT) continue;
        const StrView name = mac_token_text(m, i);
        if (!sv_eq_cstr(name, "#available") && !sv_eq_cstr(name, "#unavailable")) return true;
    }
    return false;
}

/* The first token of the statements in the closure that opens at `open` and closes at `close`. */
static uint32_t first_statement(const Mac *m, const AstExpr *closure, uint32_t open, uint32_t close) {
    const uint32_t i = open + 1;
    bool signature = closure->as.closure.attrs.count > 0 || closure->as.closure.capture_count > 0 ||
                     closure->as.closure.param_count > 0 || closure->as.closure.is_async || closure->as.closure.is_throws ||
                     closure->as.closure.ret_type;
    /* `() in` and `[] in` leave nothing in the tree. */
    const TokKind k = m->tokens[i].kind;
    signature |= (k == TOK_LPAREN || k == TOK_LBRACKET) && mac_closing(m, i) == i + 1 && sv_eq_cstr(mac_token_text(m, i + 2), "in");
    if (!signature) return i;
    for (uint32_t j = i; j < close; j++) {
        const TokKind at = m->tokens[j].kind;
        if (at == TOK_LPAREN || at == TOK_LBRACKET || at == TOK_LBRACE || at == TOK_STRING_HEAD) {
            j = mac_closing(m, j);
            if (j == 0) return 0;
        } else if (sv_eq_cstr(mac_token_text(m, j), "in")) {
            return j + 1;
        }
    }
    return 0;
}

/* A new name, and the same with DOLLAR for a text. */
static StrView new_name(Mac *m, const char *stem, const char **spelled) {
    const StrView name = ds_fresh(m->c, stem);
    *spelled = mac_format(m, DOLLAR "%.*s", (int)name.len - 1, name.ptr + 1);
    return name;
}

bool mac_expand_playground(Mac *m, AstDecl *d, DsVec *out) {
    AstExpr *use = d->as.pound_decl.expr;
    const SrcLoc loc = use->loc;
    if (d->attrs.count > 0 || d->mods != 0) return mac_refuse(m, loc, "'#Playground' with attributes or modifiers");
    if (!mac_lex_file(m, loc)) return false;
    const uint32_t at = mac_token_at(m, loc.offset);
    if (m->tokens[at].start != loc.offset || m->tokens[at].kind != TOK_HASH_IDENT) {
        return mac_refuse(m, loc, "this playground is not in the text of the file");
    }

    /* `#Playground("name") { ... }` or `#Playground("name", body: { ... })`, both also without a name */
    const uint32_t args = use->as.pound.arg_count, trailers = use->as.pound.trailer_count;
    const AstCallArg *a = use->as.pound.args;
    const uint32_t names = args - (args > 0 && sv_eq_cstr(a[args - 1].label, "body"));
    AstExpr *body = trailers == 1 ? use->as.pound.trailers[0].closure : names < args ? a[args - 1].value : NULL;
    if (!body || names > 1 || trailers + (args - names) != 1 || (names == 1 && a[0].label.len > 0) ||
        (trailers == 1 && use->as.pound.trailers[0].label.len > 0) || body->kind != EXPR_CLOSURE) {
        return mac_refuse(m, loc, "'#Playground' needs a closure, and no more than a name before it");
    }
    uint32_t open = at + 1;
    while (m->tokens[open].kind != TOK_LPAREN && m->tokens[open].kind != TOK_LBRACE && m->tokens[open].kind != TOK_EOF) open++;
    const uint32_t start = open;
    if (m->tokens[open].kind == TOK_LPAREN) {
        const uint32_t close = mac_closing(m, open);
        if (trailers == 1) {
            open = close + 1;
        } else {
            for (open++; open < close && m->tokens[open].start != body->loc.offset; open++) {}
        }
    }
    const uint32_t close = m->tokens[open].kind == TOK_LBRACE ? mac_closing(m, open) : 0;
    const uint32_t first = close ? first_statement(m, body, open, close) : 0;
    if (first == 0) return mac_refuse(m, loc, "this form of '#Playground'");
    if (has_pound(m, start, close)) return mac_refuse(m, loc, "a macro or '#' value inside of a '#Playground'");
    if ((first == close) != (body->as.closure.body_count == 0)) {
        return mac_refuse(m, loc, "the statements of this playground were not found in the text");
    }

    const char *container, *run, *entry, *record, *found;
    new_name(m, "playground_container", &container);
    const StrView run_name = new_name(m, "playground_run", &run);
    new_name(m, "playground_entry", &entry);
    new_name(m, "playground_record", &record);
    new_name(m, CONTAINER, &found);

    AstExpr *copy = ds_clone_expr(m->c, use), *call = ds_expr(m->c, EXPR_CALL, loc);
    call->as.call.callee = ds_ident(m->c, run_name, loc);
    call->as.call.args = copy->as.pound.args;
    call->as.call.arg_count = args;
    call->as.call.trailers = copy->as.pound.trailers;
    call->as.call.trailer_count = trailers;
    if (first < close) {
        AstExpr *closure = trailers == 1 ? copy->as.pound.trailers[0].closure : copy->as.pound.args[args - 1].value;
        const uint32_t count = closure->as.closure.body_count;
        AstStmt **list = ARENA_ALLOC_N(m->c->arena, AstStmt *, count + 1);
        list[0] = ds_expr_stmt(m->c, ds_call1(m->c, ds_ident(m->c, sv_from_cstr("$__Marker"), body->loc), "utf8offset",
                                              ds_int(m->c, m->tokens[first].start - loc.offset, body->loc), body->loc));
        memcpy(list + 1, closure->as.closure.body, count * sizeof(AstStmt *));
        closure->as.closure.body = list;
        closure->as.closure.body_count = count + 1;
    }

    Text t = { .c = m->c };
    mac_put(&t, HIDDEN("type", "Playgrounds") "fileprivate enum %s {\n"
            "@MainActor @Sendable private static func %s(_ name: String? = nil, "
            "body: @MainActor @Sendable () async throws -> ()) async throws {\ntry await body()\n}\n", container, run);
    mac_put(&t, "private struct " DOLLAR "__Marker {\nlet utf8offset: Int\n@discardableResult init(utf8offset: Int) {\n"
            "self.utf8offset = utf8offset\n}\n}\n");
    mac_put(&t, "@MainActor @Sendable fileprivate static func %s() async throws {\ntry await %e\n}\n}\n", entry, call);
    mac_put(&t, "@section(\"__DATA_CONST,__swift5_tests\")\n@used\n" HIDDEN("property", "playgrounds")
            "nonisolated private let %s: Playgrounds.__PlaygroundsContentRecord = (\n0x706c6179,\n0,\n"
            "{ outValue, type, hint, _ in\nPlaygrounds.__store(\n", record);
    /* Only a name that is written as a string is known without running the program. */
    if (names == 1 && (a[0].value->kind == EXPR_STRING || a[0].value->kind == EXPR_STRING_INTERP)) mac_put(&t, "%e", a[0].value);
    else mac_put(&t, "nil");
    mac_put(&t, ",\n%s.%s,\nline: %d,\ncolumn: %d,\nat: outValue,\nasTypeAt: type,\nwithHintAt: hint\n)\n},\n0,\n0\n)\n",
            container, entry, loc.line, loc.col);
    mac_put(&t, HIDDEN("type", "playgrounds") "enum %s: Playgrounds.__PlaygroundsContentRecordContainer {\n"
            "nonisolated static var __playgroundsContentRecord: Playgrounds.__PlaygroundsContentRecord {\n%s\n}\n}\n", found, record);
    AstDecl **decls;
    uint32_t count;
    if (!mac_parse(m, &t, loc, &decls, &count)) return false;
    for (uint32_t i = 0; i < count; i++) ds_push(m->c, out, decls[i]);
    return true;
}

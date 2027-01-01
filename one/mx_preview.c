/*
 * mx_preview.c: fast native expansion for standard freestanding `#Preview`
 * (PreviewsMacros.SwiftUIView) declarations. Matches the plugin server output
 * for `#Preview { ... }`, `#Preview("...") { ... }`, `#Preview(traits: ...) { ... }`,
 * and `#Preview("...", traits: ...) { ... }`.
 *
 * Any unrecognized, attributed, diagnostic-producing, or complex form
 * (including `@Previewable`, `@State`, `body:`, `arguments:`, `as:`, comments
 * in headers, or multiple trailing closures) returns false so the caller falls
 * back to the toolchain plugin server. Set `RAPIDC_NO_NATIVE_PREVIEW=1` to
 * disable this fast path entirely.
 */
#include "mx_in.h"

#include "lexer.h"

#include <stdlib.h>
#include <string.h>

static bool is_safe_file_id(const char *id) {
    if (!id || !id[0]) return false;
    for (const unsigned char *p = (const unsigned char *)id; *p; p++) {
        if (*p < 0x20u || *p == 0x7fu || *p == '"' || *p == '\\') return false;
    }
    return true;
}

static bool has_comment(const char *ptr, uint32_t from, uint32_t to) {
    if (to <= from + 1u) return false;
    for (uint32_t i = from; i + 1u < to; i++) {
        if (ptr[i] == '/' && (ptr[i + 1u] == '/' || ptr[i + 1u] == '*')) return true;
    }
    return false;
}

static bool is_safe_discriminator(const char *disc) {
    if (!disc || !disc[0]) return false;
    for (const unsigned char *p = (const unsigned char *)disc; *p; p++) {
        const unsigned char c = *p;
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == '$';
        if (!ok) return false;
    }
    return true;
}

static bool is_blocked_body_attr(StrView name) {
    return sv_eq_cstr(name, "@Previewable") || sv_eq_cstr(name, "@State");
}

static bool is_blocked_body_ident(StrView name) {
    return sv_eq_cstr(name, "Previewable") || sv_eq_cstr(name, "State");
}

/*
 * Validates the parenthesized argument list of `#Preview(...)`, stopping at the
 * matching `)`. Allows:
 *   ( <plain string> )
 *   ( traits: <expr> (, <expr>)* )
 *   ( <plain string>, traits: <expr> (, <expr>)* )
 * Everything else returns false so the plugin server handles it.
 */
static bool scan_preview_args(Lexer *lex, Token lparen, uint32_t *out_rparen_end) {
    uint32_t paren = 1u, bracket = 0u, brace = 0u;
    uint32_t prev_end = lparen.start + lparen.len;
    uint32_t arg_index = 0u;
    bool arg_has_tok = false;
    bool saw_traits = false;
    bool in_label_check = true;
    bool has_pending_label = false;
    StrView pending_label = {0};
    uint32_t ternary_depth = 0u;
    bool first_is_string = false;

    for (;;) {
        Token tok = lexer_next(lex);
        if (tok.kind == TOK_EOF || tok.kind == TOK_INVALID || lex->unterminated_comment) return false;
        if (has_comment(lex->src, prev_end, tok.start)) return false;
        prev_end = tok.start + tok.len;

        if (tok.kind == TOK_LPAREN) {
            if (paren == 1u && bracket == 0u && brace == 0u) {
                if (has_pending_label) return false;
                if (!saw_traits && !(arg_index == 0u && !arg_has_tok)) return false;
                arg_has_tok = true;
                in_label_check = false;
            }
            paren++;
            continue;
        }
        if (tok.kind == TOK_RPAREN) {
            if (paren == 1u) {
                if (bracket != 0u || brace != 0u || !arg_has_tok || has_pending_label || ternary_depth != 0u) {
                    return false;
                }
                if (arg_index == 0u && !first_is_string && !saw_traits) return false;
                *out_rparen_end = tok.start + tok.len;
                return true;
            }
            paren--;
            continue;
        }
        if (tok.kind == TOK_LBRACKET) { bracket++; continue; }
        if (tok.kind == TOK_RBRACKET) { if (!bracket) return false; bracket--; continue; }
        if (tok.kind == TOK_LBRACE) { brace++; continue; }
        if (tok.kind == TOK_RBRACE) { if (!brace) return false; brace--; continue; }

        /* Disallow nested macro/directive/attribute tokens inside header arguments. */
        if (tok.kind == TOK_HASH_IDENT || tok.kind == TOK_HASH ||
            tok.kind == TOK_HASH_IF || tok.kind == TOK_HASH_ELSEIF ||
            tok.kind == TOK_HASH_ELSE || tok.kind == TOK_HASH_ENDIF ||
            tok.kind == TOK_ATTR || tok.kind == TOK_AT) {
            return false;
        }

        if (paren != 1u || bracket != 0u || brace != 0u) continue;

        /* Top level inside `#Preview(...)` */
        if (tok.kind == TOK_COMMA) {
            if (!arg_has_tok || has_pending_label || ternary_depth != 0u) return false;
            if (arg_index == 0u && !first_is_string && !saw_traits) return false;
            arg_index++;
            arg_has_tok = false;
            in_label_check = true;
            continue;
        }
        if (tok.kind == TOK_COLON) {
            if (has_pending_label) {
                if (!sv_eq_cstr(pending_label, "traits") || saw_traits) return false;
                if (!(arg_index == 0u || (arg_index == 1u && first_is_string))) return false;
                saw_traits = true;
                has_pending_label = false;
                in_label_check = false;
                arg_has_tok = false; /* require a non-empty trait expression after `traits:` */
                continue;
            }
            if (ternary_depth > 0u) {
                ternary_depth--;
                continue;
            }
            return false;
        }
        if (tok_is_op(tok, lex, "?")) {
            if (!saw_traits || !arg_has_tok) return false;
            ternary_depth++;
            continue;
        }
        if (in_label_check && !arg_has_tok) {
            if (arg_index == 0u && tok.kind == TOK_STRING &&
                !(tok.flags & (TOK_FLAG_RAW_STR | TOK_FLAG_MULTI_STR))) {
                first_is_string = true;
                arg_has_tok = true;
                in_label_check = false;
                continue;
            }
            if (tok.kind == TOK_IDENT && !saw_traits) {
                pending_label = tok_text(lex, tok);
                has_pending_label = true;
                arg_has_tok = true;
                continue;
            }
            if (saw_traits) {
                arg_has_tok = true;
                in_label_check = false;
                continue;
            }
            return false;
        }
        if (has_pending_label) return false;
        if (!saw_traits) return false;
        arg_has_tok = true;
    }
}

typedef enum PreviewKind {
    PREVIEW_SWIFTUI = 0,
    PREVIEW_KIT,
    PREVIEW_COMMON,
} PreviewKind;

static bool emit_preview_source(Arena *arena, PreviewKind kind, const char *disc, const char *file_id, SrcLoc loc,
                                StrView args, StrView body, StrView *out) {
    OneText t = {.arena = arena};
    one_text(&t,
             "@available(iOS 17.0, macOS 14.0, tvOS 17.0, visionOS 1.0, watchOS 10.0, *)\n"
             "nonisolated struct %s15PreviewRegistryfMu_: DeveloperToolsSupport.PreviewRegistry {\n"
             "    static var fileID: String {\n"
             "        \"%s\"\n"
             "    }\n"
             "    static var line: Int {\n"
             "        %u\n"
             "    }\n"
             "    static var column: Int {\n"
             "        %u\n"
             "    }\n"
             "\n"
             "    @MainActor static func makePreview() throws -> DeveloperToolsSupport.Preview {\n"
             "        DeveloperToolsSupport.Preview",
             disc, file_id, loc.line, loc.col);
    if (args.len) one_text_sv(&t, args);
    const char *close_tail = "\n            }\n        }\n    }\n}";
    const char *close_nl = "            }\n        }\n    }\n}";
    const char *indent = "                ";
    if (kind == PREVIEW_SWIFTUI) {
        one_text(&t,
                 " {\n"
                 "            func __b_buildView(@SwiftUI.ViewBuilder body: () -> any SwiftUI.View) -> any SwiftUI.View {\n"
                 "                body()\n"
                 "            }\n"
                 "            return __b_buildView {");
    } else if (kind == PREVIEW_KIT) {
        one_text(&t,
                 " {\n"
                 "            @resultBuilder struct __B_Builder<Content> {\n"
                 "                static func buildBlock(_ content: Content) -> Content {\n"
                 "                    content\n"
                 "                }\n"
                 "            }\n"
                 "            func __b_buildContent<Content>(@__B_Builder<Content> build: () -> Content) -> Content {\n"
                 "                build()\n"
                 "            }\n"
                 "            return __b_buildContent {");
    } else {
        one_text(&t, " {");
        close_tail = "\n        }\n    }\n}";
        close_nl = "        }\n    }\n}";
        indent = "            ";
    }

    uint32_t from = 0u, to = body.len;
    while (from < to && (body.ptr[from] == ' ' || body.ptr[from] == '\t')) from++;
    while (to > from && (body.ptr[to - 1u] == ' ' || body.ptr[to - 1u] == '\t')) to--;
    bool only_ws = true;
    for (uint32_t i = from; i < to; i++) {
        if (body.ptr[i] != ' ' && body.ptr[i] != '\t' && body.ptr[i] != '\r' && body.ptr[i] != '\n') {
            only_ws = false;
            break;
        }
    }
    if (only_ws) {
        one_text(&t, "%s", close_tail);
    } else {
        const StrView trimmed = sv_make(body.ptr + from, to - from);
        if (trimmed.ptr[0] != '\n' && trimmed.ptr[0] != '\r') one_text(&t, "\n%s", indent);
        one_text_sv(&t, trimmed);
        if (trimmed.ptr[trimmed.len - 1u] != '\n' && trimmed.ptr[trimmed.len - 1u] != '\r') {
            one_text(&t, "%s", close_tail);
        } else {
            one_text(&t, "%s", close_nl);
        }
    }
    *out = sv_make(t.items, t.count);
    return true;
}

bool mx_try_native_preview(Arena *arena, const MxTexts *texts, const MxUse *use, StrView *out) {
    const char *disable = getenv("RAPIDC_NO_NATIVE_PREVIEW");
    if (disable && disable[0] && strcmp(disable, "0") != 0) return false;
    if (!texts || !use || !use->macro) return false;
    if (use->role != MX_DECLARATION || use->whole.len != 0u) return false;
    if (!sv_eq_cstr(use->module, "PreviewsMacros")) return false;
    PreviewKind kind;
    if (sv_eq_cstr(use->type, "SwiftUIView")) kind = PREVIEW_SWIFTUI;
    else if (sv_eq_cstr(use->type, "KitViewMacro")) kind = PREVIEW_KIT;
    else if (sv_eq_cstr(use->type, "Common")) kind = PREVIEW_COMMON;
    else return false;
    if (!sv_eq_cstr(use->macro->name, "Preview")) return false;
    if (!is_safe_discriminator(use->discriminator)) return false;

    const MxSource *s = mx_text_of(texts, use->piece);
    if (!s || s->use.line != 0u || !is_safe_file_id(s->id)) return false;
    const SrcLoc loc = mx_loc(texts, use->piece);
    if (!loc.line || !loc.col) return false;

    Lexer lex;
    lexer_init(&lex, use->piece.ptr, use->piece.len);
    Token tok = lexer_next(&lex);
    if (tok.kind != TOK_HASH_IDENT || !sv_eq_cstr(tok_text(&lex, tok), "#Preview")) return false;

    StrView args = {0};
    tok = lexer_next(&lex);
    if (tok.kind == TOK_LPAREN) {
        uint32_t rparen_end = 0u;
        if (!scan_preview_args(&lex, tok, &rparen_end)) return false;
        args = sv_make(use->piece.ptr + tok.start, rparen_end - tok.start);
        tok = lexer_next(&lex);
    }
    if (tok.kind != TOK_LBRACE || lex.unterminated_comment) return false;
    const uint32_t body_start = tok.start + tok.len;

    /* Scan trailing closure body to matching `}` and reject forms needing plugin transforms/diagnostics. */
    uint32_t brace = 1u, paren = 0u, bracket = 0u;
    bool prev_at = false;
    bool saw_newline = false;
    uint32_t body_end = 0u;
    for (;;) {
        Token t = lexer_next(&lex);
        if (t.kind == TOK_EOF || t.kind == TOK_INVALID || lex.unterminated_comment) return false;
        if (t.flags & TOK_FLAG_AT_BOL) saw_newline = true;
        if (t.kind == TOK_ATTR && is_blocked_body_attr(tok_text(&lex, t))) return false;
        if (prev_at && t.kind == TOK_IDENT && is_blocked_body_ident(tok_text(&lex, t))) return false;
        prev_at = (t.kind == TOK_AT);

        if (t.kind == TOK_LBRACE) { brace++; continue; }
        if (t.kind == TOK_RBRACE) {
            if (brace == 1u) {
                if (paren != 0u || bracket != 0u) return false;
                body_end = t.start;
                break;
            }
            brace--;
            continue;
        }
        if (t.kind == TOK_LPAREN) { paren++; continue; }
        if (t.kind == TOK_RPAREN) { if (!paren) return false; paren--; continue; }
        if (t.kind == TOK_LBRACKET) { bracket++; continue; }
        if (t.kind == TOK_RBRACKET) { if (!bracket) return false; bracket--; continue; }
        /* Bail out on closure signature (`x in`) before the first newline. */
        if (!saw_newline && brace == 1u && paren == 0u && bracket == 0u && t.kind == TOK_IDENT && t.kw == KW_IN) {
            return false;
        }
    }

    /* Reject multiple trailing closures or trailing tokens after the closing `}`. */
    Token extra = lexer_next(&lex);
    if (extra.kind != TOK_EOF || lex.unterminated_comment) return false;

    if (!out || !arena) return true;
    const StrView body = sv_make(use->piece.ptr + body_start, body_end - body_start);
    return emit_preview_source(arena, kind, use->discriminator, s->id, loc, args, body, out);
}

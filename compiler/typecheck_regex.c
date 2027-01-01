/*
 * typecheck_regex.c: the type of a regex literal, Regex<Substring> or Regex<(Substring, ...)>. It depends only on the
 * captures that regex_text.c finds in the pattern.
 */
#include "regex_text.h"
#include "typecheck_image.h"

/* The place that is `at` bytes behind the start of the literal, which can have several lines. */
static SrcLoc place_in(const AstExpr *e, uint32_t at) {
    SrcLoc loc = e->loc;
    const StrView s = e->as.lit;
    loc.offset += at;
    loc.len = 1;
    for (uint32_t i = 0; i < at && i < s.len; i++) {
        loc.col++;
        if (s.ptr[i] != '\n') continue;
        loc.line++;
        loc.col = 1;
    }
    return loc;
}

/* What the literal gives: the whole match, then the captures. */
static TcType *output_type(TcContext *ctx, const RegexText *text) {
    TcType *part = tc_mk_prim(ctx, TC_PRIM_SUBSTRING);
    if (!text->capture_count) return part;
    TcTupleElem *parts = ARENA_ALLOC_N(&ctx->arena, TcTupleElem, text->capture_count + 1u);
    parts[0].type = part;
    for (uint32_t i = 0; i < text->capture_count; ++i) {
        parts[i + 1u].label = arena_copy_sv(&ctx->arena, text->captures[i].name);
        parts[i + 1u].type = text->captures[i].optional ? tc_mk_opt(ctx, part) : part;
    }
    return tc_mk_tuple(ctx, parts, text->capture_count + 1u);
}

TcType *tc_regex_literal(TcContext *ctx, const AstExpr *e) {
    const StrView module = sv_from_cstr("_StringProcessing"), name = sv_from_cstr("Regex");
    const uint32_t tid = ctx->opts.image ? tc_image_typedef(ctx, sdk_find_nominal(ctx->opts.image, module, name))
                                         : tc_sdk_find_and_register_type(ctx, module, name);
    RegexText text;
    regex_text(&ctx->arena, e->as.lit, &text);
    if (text.answer == REGEX_WRONG && ctx->opts.image) {
        tc_diag_emit(ctx, TC_DIAG_ERROR, place_in(e, text.at), "cannot parse regular expression: %s", text.message);
        return tc_mk_error(ctx);
    }
    if (tid == TC_NO_INDEX || text.answer != REGEX_FINE) return tc_mk_unknown(ctx);
    TcType **args = ARENA_ALLOC_N(&ctx->arena, TcType *, 1u);
    args[0] = output_type(ctx, &text);
    return tc_mk_nominal(ctx, ctx->typedefs[tid].module, ctx->typedefs[tid].name, args, 1u, tid);
}

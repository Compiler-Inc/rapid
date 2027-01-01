/*
 * mx_in.h: between mx_text.c, mx_context.c and mx_request.c.
 */
#ifndef RAPIDC_ONE_MX_IN_H
#define RAPIDC_ONE_MX_IN_H

#include "mx.h"

/* A declaration, accessor or closure that a macro can stand in. */
typedef struct MxContext {
    uint32_t from, to;
    uint32_t parent;                   /* its number, UINT32_MAX: none */
    const char *kind;                  /* as the plugins call it */
    StrView shown;                     /* itself without its bodies and initial values */
} MxContext;

struct MxSource {
    StrView text;
    const char *name, *id;
    uint32_t *starts, *ends;           /* of each token; what it owns behind it is part of it */
    uint32_t *pairs;                   /* for a bracket the number of the one that belongs to it, else its own */
    char *signs;                       /* the first character of each token */
    uint32_t *lines;                   /* where each line begins */
    const MxContext *contexts;         /* by where they begin, outer ones first */
    SrcLoc use;                        /* of an expansion; line 0: this is a file */
    const Dcl *macro;                  /* what was expanded */
    uint8_t role;                      /* MxRole */
    const MxSource *outer;             /* the text of the use */
    uint32_t base;                     /* what lies in front of it in the text that was parsed */
    uint32_t token_count, line_count, context_count;
};

/* How many of the ascending numbers are not above `limit`. */
static inline uint32_t mx_count_up_to(const uint32_t *numbers, uint32_t count, uint32_t limit) {
    uint32_t low = 0, high = count;
    while (low < high) {
        const uint32_t mid = low + (high - low) / 2;
        if (numbers[mid] <= limit) low = mid + 1;
        else high = mid;
    }
    return low;
}

Arena *mx_texts_arena(const MxTexts *t);

/* The innermost one around `piece`, but not one that is the piece itself. NULL: it stands at the top. */
const MxContext *mx_context_of(const MxSource *s, StrView piece);

/* Fast native expansion for standard freestanding `#Preview` (PreviewsMacros.SwiftUIView) declarations.
 * When `out` and `arena` are non-NULL, writes the expanded source into `*out`.
 * Returns false on any unrecognized, attributed, diagnostic-producing, or opted-out form so caller falls back. */
bool mx_try_native_preview(Arena *arena, const MxTexts *texts, const MxUse *use, StrView *out);

#endif /* RAPIDC_ONE_MX_IN_H */

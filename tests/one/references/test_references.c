/* Weak and unowned references hold objects, and weak ones may lose them: what the checker says of members, locals,
 * globals and capture lists. Lines and texts are those of the stock compiler 6.4.4. */
#include "parser.h"
#include "typecheck.h"

#include <stdio.h>
#include <string.h>

typedef struct {
    const char *source;
    uint32_t line;       /* of the first error, 0 for a right program */
    const char *errors;  /* all texts, each ended by a line break */
} Case;

#define OPTIONAL(type) "'weak' variable should have optional type '" type "?'\n"
#define CLASS(word, type) "'" word "' may only be applied to class and class-bound protocol types, not '" type "'\n"
#define TYPES "final class C {}\nstruct S {}\n"

static const Case cases[] = {
    {TYPES "func f(_ s: C) { weak var w: C? = s; _ = w }", 0, ""},
    {TYPES "func f(_ s: C) { weak var w: C = s; _ = w }", 3, OPTIONAL("C")},
    {TYPES "func f(_ s: C) { let g = { () -> Void in\nweak var w: C = s; _ = w }; g() }", 4, OPTIONAL("C")},
    {TYPES "func f(_ s: C) {\nfunc g() { weak var w: C = s; _ = w }\ng() }", 4, OPTIONAL("C")},
    {TYPES "struct T { var n: Int { weak var w: C = C(); _ = w; return 1 } }", 3, OPTIONAL("C")},
    {TYPES "class D { weak var w: C = C() }", 3, OPTIONAL("C")},
    {TYPES "weak var w: C = C()", 3, OPTIONAL("C")},
    {TYPES "func f(_ s: C) -> C? { weak var w = s; return w }", 0, ""},
    {TYPES "func f() { weak var w = 5; _ = w }", 3, CLASS("weak", "Int")},
    {TYPES "func f() { weak var w: S? = S(); _ = w }", 3, CLASS("weak", "S")},
    {TYPES "func f() { weak var w: S = S(); _ = w }", 3, CLASS("weak", "S") OPTIONAL("S")},
    {TYPES "func f() { weak var w: C?? = nil; _ = w }", 3, CLASS("weak", "C?")},
    {TYPES "func f(_ s: C) { unowned let u: C? = s; _ = u }", 0, ""},
    {TYPES "func f() { unowned let u = S(); _ = u }", 3, CLASS("unowned", "S")},
    {TYPES "func f() { unowned(safe) let u = S(); _ = u }", 3, CLASS("unowned", "S")},
    {TYPES "func f() { unowned(unsafe) let u = S(); _ = u }", 3, CLASS("unowned(unsafe)", "S")},
    {TYPES "func f(_ s: C, _ t: C) { let g = { [weak s, unowned t] in _ = s; _ = t }; g() }", 0, ""},
    {TYPES "func f(_ s: S) { let g = { [weak s] in _ = s }; g() }", 3, CLASS("weak", "S")},
    {TYPES "func f(_ n: Int) { let g = { [unowned n] in _ = n }; g() }", 3, CLASS("unowned", "Int")},
    {TYPES "extension C { static func f() { let g = { [weak self] in _ = self }; g() } }", 3, CLASS("weak", "C.Type")},
};

static bool run(const Case *c) {
    Arena arena;
    arena_init(&arena, 65536);
    ParseResult parse = {0};
    const SourceFile *file = parse_source_file(&arena, c->source, (uint32_t)strlen(c->source), &parse);
    bool good = file && parse.ok;
    if (!good) fprintf(stderr, "not parsed: %s\n", c->source);
    if (good) {
        TcContext *ctx = tc_create(NULL);
        TcResult result = {0};
        char errors[1024] = "";
        size_t used = 0;
        uint32_t line = 0;
        (void)tc_check_file(ctx, file, &result);
        for (uint32_t i = 0; i < tc_diag_count(ctx); ++i) {
            const TcDiag *d = tc_diag_at(ctx, i);
            if (d->severity != TC_DIAG_ERROR) continue;
            if (!line) line = d->line;
            int n = snprintf(errors + used, sizeof errors - used, "%s\n", d->msg);
            if (n < 0 || (size_t)n >= sizeof errors - used) break;
            used += (size_t)n;
        }
        good = line == c->line && !strcmp(errors, c->errors);
        if (!good) fprintf(stderr, "%s\nexpected at line %u: %sgot at line %u: %s\n", c->source, c->line, c->errors, line, errors);
        tc_destroy(ctx);
    }
    arena_free(&arena);
    return good;
}

int main(void) {
    unsigned failed = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) failed += !run(&cases[i]);
    printf("references: %zu programs, %u failed\n", sizeof cases / sizeof cases[0], failed);
    return failed != 0;
}

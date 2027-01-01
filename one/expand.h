/*
 * expand.h: from what is written to what is declared, and from there to what is compiled. Everything that rewrites a
 * syntax tree is called from here, in one order. The passes themselves stay where they are (desugar*, macro_expand,
 * conf_*); this gives them the facts they ask for, taken from dcl.h, and notes which capabilities they used.
 *
 * In pipe_open, each step for all files before the next one starts:
 *   1  parse
 *   2  #if: keep the branch that counts, everywhere (one_choose_branches). Nothing later sees an IF_CONFIG node
 *      Then patterns and other things that the parser leaves in two forms are brought into one (one_normal_forms)
 *   3  dcl_open_images, dcl_add_headers, dcl_add_names: attributes can now be told apart (dcl_attr)
 *   4  declaration macros, property wrappers, lazy, synthesized members (one_expand_decls). Also the short spellings, so
 *      that checker and builder see an expression in both cases: `if let x` gets the expression x (`self` a SELF), and
 *      the items `[x]`, `[weak self]`, `[unowned x]` of a capture list their initial value
 *   5  dcl_add_members; then dcl_add_member for what a later answer adds
 *   6  dcl_infer_all: types of bindings without annotation
 * In pipe_emit_file, from inside the checker, because these need types of expressions:
 *   7  result builders, interpolation (one_expand_body)
 * A pass that cannot do its work refuses; it never leaves the tree as it was and goes on.
 */
#ifndef RAPIDC_ONE_EXPAND_H
#define RAPIDC_ONE_EXPAND_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The conditions are those of the options: os, arch, targetEnvironment, canImport, compiler, swift, $Feature, -D. Works
 * on declarations, statements, switch cases, members of postfix chains and attributes. Interfaces of modules pass
 * through the same function. False: a condition is not known; refused. */
bool one_choose_branches(OneCx *cx, SourceFile *file);

/* tb_pattern.c. After `let` and inside parentheses the parser keeps patterns as expressions. Afterwards PAT_EXPR is only
 * what `~=` compares, or `E.a`. Run again on what a macro or a builder made. */
void one_normal_forms(OneCx *cx, SourceFile *file);
/* The same for one declaration, such as a library function whose body the SDK image keeps. A second time changes nothing. */
void one_normal_body(Arena *arena, AstDecl *decl);

/* Step 4. Derived members need all files, so the call for file 0 expands every file and the others do nothing. Order:
 * macros, wrappers, derived members, lazy, short forms. Each pass runs alone; when it changed the tree or refused, its
 * capability is noted in OneFile.cap_used of the file it worked on: MACROS, OBSERVATION, WRAPPERS, ACCESSORS (lazy),
 * DERIVED, CODABLE. */
bool one_expand_decls(OneCx *cx, SourceFile *file, uint32_t index);
/* After dcl_infer_all: do the parts of the types with derived members conform, where that was not known yet? The files of
 * a type with one that does not, or where it is still not known, are refused. */
bool one_check_derived(OneCx *cx);

/* Step 7. Called by the checker for one body or closure; can be called again for the same input and gives an equal
 * tree, since the checker may try several overloads. Has no other effect than its result: whoever calls it notes BUILDERS
 * and INTERPOLATION. `builder` is a type, since a generic builder has arguments. */
bool one_expand_body(OneCx *cx, const Dcl *scope, AstStmt *const *stmts, uint32_t count, const Ty *builder,
                     AstStmt *const **out, uint32_t *out_count);
/* `type`: for an interpolated string the type of the literal itself, else NULL. NULL: refused. */
/* For TcOptions.interpolate; `data`: the OneModule. */
AstExpr *one_interpolate(const void *data, Arena *arena, const AstExpr *e, AstExpr *start, AstExpr *result);
/* For TcOptions.build, the same. */
struct TcBuildJob;
const AstStmt *one_build(const void *data, Arena *arena, const struct TcBuildJob *job, const char **why);
const AstExpr *one_expand_expr(OneCx *cx, const Dcl *scope, const AstExpr *e, const Ty *type);
/* `#name` as a default argument of `func`, which is written in `d`, a tree of a library: each gets its expansion. */
void one_expand_defaults(OneCx *cx, const Dcl *func, AstDecl *d);

/* A SourceFile without any IF_CONFIG, unexpanded macro or wrapper: checked before step 5 and in tests. */
bool one_expand_verify(OneCx *cx, const SourceFile *file);

/* caps_scan.c, after the typed tree is built: the capabilities that no node shows. */
struct TtFile;
bool one_scan_caps(OneCx *cx, const struct TtFile *file);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_EXPAND_H */

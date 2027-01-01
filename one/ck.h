/*
 * ck.h: rules about declarations, for programs that are wrong. What a rule finds is an error in the source: the file is
 * refused with the words and the id of the stock compiler, at the same line.
 *
 *   ck_marks.c      words and attributes where they do not belong; ck_marks.def says what may stand on what
 *   ck_access.c     who sees what: uses of hidden members, and declarations that show a type that fewer may see
 *   ck_available.c  uses of what older systems do not have
 *   ck_names.c      names that are declared twice, raw values that two cases share
 *   ck_types.c      what types say about themselves, and the members that each kind of type may have
 *   ck_override.c   members of classes beside those of their superclasses
 *   ck_conform.c    conformances that lack something, or hide it
 *   ck_operators.c  operators and what declares them
 *   ck_written.c    written types that mean nothing
 *   ck_places.c     words of written types, nested types, stored values and accessors where they may not stand
 *   ck_text.c       how messages name types and declarations
 *   ck_enum.c       raw types, and enums that contain themselves
 *   ck_unfound.c    names in bodies that are declared nowhere
 *   ck_objc.c       types that Objective-C cannot name, and @main
 *
 * A rule never guesses. Where a fact is not known (dcl.h) it is silent: what needs the fact later refuses the file for
 * that reason. A rule that calls a right program wrong is a worse fault than one that is missing.
 */
#ifndef RAPIDC_ONE_CK_H
#define RAPIDC_ONE_CK_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* `id`: the name of the message in the stock compiler, as -debug-diagnostic-names prints it. Always returns false. */
bool ck_error_at(OneCx *cx, const char *place, SrcLoc loc, const char *id, const char *fmt, ...)
    __attribute__((format(printf, 5, 6)));
#define ck_error(cx, loc, id, ...) ck_error_at((cx), ONE_HERE, (loc), (id), __VA_ARGS__)

/* The words and attributes of a file, as written: after the names of the module are entered and before anything is
 * expanded, since expansion takes attributes away and adds declarations of its own. */
void ck_marks(OneCx *cx, SourceFile *source);
/* Names that a parameter list or a body declares twice. At the same time. */
void ck_local_names(OneCx *cx, SourceFile *source);
/* Words of written types, nested types, stored values and accessors where they may not stand. At the same time. */
/* `block[at]` is an `if`, `guard` or `while`: notes what only newer systems reach. At the same time. */
void ck_note_reached(OneCx *cx, AstStmt *const *block, uint32_t at, uint32_t count);
void ck_places(OneCx *cx, SourceFile *source);
/* All other rules, for the declarations of cx->file. After dcl_infer_all. False: something is not known that nothing else
 * may ask for, so ck_written has to look why. */
bool ck_file(OneCx *cx);
/* Written types that mean nothing, for a file that is refused already. */
void ck_written(OneCx *cx);
/* The arguments written on a named type meet its arity and requirements. */
void ck_check_arguments(OneCx *cx, const AstType *t, const Dcl *d, const Dcl *from);
/* A subclass must meet the requirements of the alias it uses for its superclass. */
void ck_check_super_alias(OneCx *cx, const AstType *t, const Dcl *from);

/* As messages write them: `[Int]?`, `init(x:)`, without modules and what is around a member. */
const char *ck_type_text(OneCx *cx, const Ty *t);
const char *ck_name(OneCx *cx, const Dcl *d);
/* `use`, a name in the body of `owner` that the checker does not explain: an error if it is declared nowhere, or later. */
void ck_unfound(OneCx *cx, const AstExpr *use, const Dcl *owner, bool in_closure);
/* The least that `d` allows, "private" and so on. */
const char *ck_access_name(DclAccess access);
/* Whether code inside of `from` (a module: at the top level of the file) in that file sees `d`, a declaration of this
 * module. Those of other modules: true, since lookup leaves out what they hide. */
bool ck_sees(OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file);
/* A use of `d` in an expression or a type: an error if it is hidden there. */
bool ck_use(OneCx *cx, const Dcl *d, const Dcl *from, uint32_t file, SrcLoc loc);

/* `d` says that it needs a newer system than `than` and what is around that. */
bool ck_is_newer(OneCx *cx, const Dcl *d, const Dcl *than);
/* ck_use for what older systems do not have, or nobody may use. */
bool ck_check_available(OneCx *cx, const Dcl *d, const Dcl *from, SrcLoc loc);

/* What ck_file asks of the other files. */
/* Where `word`, "private" or "private(set)", stands in front of `d`; else the start of `d`. */
SrcLoc ck_word(OneCx *cx, const AstDecl *d, const char *word);
SrcLoc ck_loc(OneCx *cx, const Dcl *d);
bool ck_is_written(OneCx *cx, const Dcl *d);
bool ck_is_written_in(OneCx *cx, const Dcl *d);       /* in the text of any file of the module */
bool ck_stands_at(OneCx *cx, SrcLoc loc, StrView word);        /* in the text of cx->file */
void ck_check_access(OneCx *cx, const Dcl *d);
void ck_check_names(OneCx *cx, const Dcl *type);       /* with its extensions in all files; NULL: the top level */
void ck_check_type(OneCx *cx, const Dcl *type_or_ext);
void ck_check_stated(OneCx *cx, const Dcl *type);      /* the protocols that it and its extensions state */
void ck_check_conformances(OneCx *cx, const Dcl *type);        /* those that this file states for it */
void ck_check_raw_type(OneCx *cx, const Dcl *type, const Dcl *raw, SrcLoc loc);       /* and what it forbids the cases */
void ck_check_contained(OneCx *cx, const Dcl *type);   /* an enum that has no size, since it contains itself */
void ck_check_objc(OneCx *cx, const Dcl *member);      /* the types of a member marked @objc */
void ck_check_selector(OneCx *cx, const Dcl *d);       /* `@objc(a:b:)`: as many pieces as parameters */
void ck_check_selectors(OneCx *cx, const Dcl *type);   /* two methods of one class that Objective-C cannot tell apart */
void ck_check_main(OneCx *cx, const Dcl *type);        /* @main on one type only */
void ck_check_override(OneCx *cx, const Dcl *d);       /* a member, with or without the word `override` */
/* No function value has to be @Sendable in `own` that is not in `wanted`, and none that is given back is less. */
bool ck_keeps_sendable(OneCx *cx, const Ty *own, const Ty *wanted);
void ck_check_required(OneCx *cx, const Dcl *cls);     /* the inits that superclasses require */
void ck_check_member(OneCx *cx, const Dcl *d);         /* a function, init, variable or the like, also at the top level */
void ck_check_alias(OneCx *cx, const Dcl *d);
void ck_check_function_words(OneCx *cx, const Dcl *d); /* `@escaping Int` */
bool ck_check_operator(OneCx *cx, const Dcl *func);    /* against the declarations of its name */
void ck_check_operator_decl(OneCx *cx, const Dcl *d);  /* `infix operator` or `precedencegroup` */

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_CK_H */

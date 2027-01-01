#ifndef RAPIDC_PARSER_H
#define RAPIDC_PARSER_H

#include "arena.h"
#include "ast.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct ParseError {
    SrcLoc loc;
    const char *msg;
    StrView tok_text;
} ParseError;

typedef struct ParseResult {
    bool ok;
    uint32_t error_count;
    ParseError first_error;
    uint32_t decl_count;
    uint32_t node_count;
} ParseResult;

/* Operators may be declared after their use, so their declarations are collected before parsing. This looks only at
   the file itself: next to other operators, one that is declared in another file gets a `fold_error`.

   Note that `ok` is about syntax only. Expressions whose operators cannot be grouped are marked in the tree, see
   AstExpr.fold_error. */
SourceFile *parse_source_file(Arena *arena, const char *src, uint32_t len, ParseResult *out_result);

/* Parse the type named by a custom attribute, including qualifiers and generic arguments.
 * Returns NULL for a built-in attribute or a spelling that cannot name a type. */
AstType *parse_attribute_type(Arena *arena, const AstAttr *attr);

/* For operators shared between files: collect the declarations of all files of the module (and of the modules it
   imports) once, then parse each file with them. NULL: nothing is declared. The table refers to `sources`, which must
   stay valid as long as it is used. */
typedef struct OperatorTable OperatorTable;
const OperatorTable *parse_operator_table(Arena *arena, const StrView *sources, uint32_t source_count);
SourceFile *parse_source_file_with(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators,
                                   ParseResult *out_result);
/* The same for a source in which `/.../` is no regular expression: language mode 5 without BareSlashRegexLiterals. */
const OperatorTable *parse_operator_table_5(Arena *arena, const StrView *sources, uint32_t source_count);
SourceFile *parse_source_file_5(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators,
                                ParseResult *out_result);
/* Names for lists of system versions, which -enable-experimental-feature AvailabilityMacro=... defines. `expand` gives the
   arguments of an attribute or a condition, with their parentheses, without such names; `args` itself where there is none.
   *why: a name is used in a wrong way. */
typedef struct ParseAvailability ParseAvailability;
struct ParseAvailability {
    StrView (*expand)(const ParseAvailability *self, Arena *arena, StrView args, const char **why);
};
/* The table for a module that has such names. The sources that are parsed with it have them replaced. */
const OperatorTable *parse_operator_table_for(Arena *arena, const StrView *sources, uint32_t source_count,
                                              bool slash_is_operator, const ParseAvailability *names);
/* The same for the text that a macro has made: it may declare names with a `$`, and everything in it stands in the line and the
 * column of `place`. */
SourceFile *parse_expansion(Arena *arena, const char *src, uint32_t len, const OperatorTable *operators, bool slash_is_operator,
                            SrcLoc place, ParseResult *out_result);

#endif /* RAPIDC_PARSER_H */

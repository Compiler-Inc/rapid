/*
 * mx.h: macros that a plugin expands. A plugin is a program of its own that reads and writes messages: 8 bytes with the
 * length, little endian, then JSON. It gets the source text of a use and gives back source text. It is never loaded into
 * the compiler: one that crashes, hangs or answers nonsense is an error at the use and nothing more.
 *
 *   mx_json.c     messages: a tree of values out of a text
 *   mx_host.c     which plugin serves a module, starting and stopping it, one question and its answer
 *   mx_text.c     a text that was parsed: which one a piece belongs to, and what blanks and comments go with the piece
 *   mx_context.c  the declarations and closures around a use, as its plugin may know them
 *   mx_request.c  the question for one use
 *   mx_expand.c   which uses there are, in what order, and their answers as declarations in the tree
 */
#ifndef RAPIDC_ONE_MX_H
#define RAPIDC_ONE_MX_H

#include "dcl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- mx_json.c ---- */

typedef enum MxKind { MX_NULL = 0, MX_FALSE, MX_TRUE, MX_NUMBER, MX_STRING, MX_ARRAY, MX_OBJECT } MxKind;
typedef struct MxValue MxValue;
struct MxValue {
    MxKind kind;
    StrView name;                      /* in an object */
    StrView text;                      /* a string without its escapes, a number as it is written */
    const MxValue *first, *next;       /* what is in it, and what follows it there */
};

/* NULL: no JSON, or more than one value. Everything is copied into the arena. */
const MxValue *mx_parse(Arena *arena, StrView text);
/* The member of an object, or NULL; also if `v` is NULL or no object. */
const MxValue *mx_member(const MxValue *v, const char *name);
/* The text of a string; empty for anything else. */
StrView mx_string(const MxValue *v);
void mx_put_string(OneText *t, StrView s);

/* ---- mx_host.c ---- */

typedef struct MxHost MxHost;

/* The processes of one module; what the options name is read at the first question. */
MxHost *mx_host_new(Arena *arena, const OneOptions *options);
void mx_host_close(MxHost *host);
/* How long a plugin may keep silent, in milliseconds. */
void mx_host_patience(MxHost *host, uint32_t ms);

typedef struct MxPrefetchJob {
    StrView module;
    StrView message;
} MxPrefetchJob;

/* Whether there is a plugin for the macros of `module`: an option names one, or it lies where the stock driver looks. */
bool mx_serves(MxHost *host, StrView module);
/* Runs independent requests in parallel across a small worker pool and caches raw JSON replies on `host`. */
void mx_host_prefetch(MxHost *host, const MxPrefetchJob *jobs, uint32_t count);
/* Sends one message to the plugin of `module` and gives the member `answer` of what comes back, NULL: *why says what went
 * wrong. A plugin that failed is stopped, and the next question starts it again. */
const MxValue *mx_ask(MxHost *host, Arena *arena, StrView module, StrView message, const char *answer, const char **why);

/* ---- mx_text.c ---- */

/* A text that was parsed: a file, or what a plugin gave. */
typedef struct MxSource MxSource;
typedef struct MxTexts MxTexts;

MxTexts *mx_texts_new(Arena *arena);
/* `name` is what messages call it, "a/use.swift"; `id` is "Module/use.swift". `use`: what it is the expansion of, NULL for
 * a file. */
struct MxUse;
MxSource *mx_text_add(MxTexts *t, StrView text, const char *name, const char *id, const struct MxUse *use);
/* Whether a piece lies in what `macro` was expanded to, at any depth. */
bool mx_is_inside(const MxTexts *t, StrView piece, const Dcl *macro);
/* Enters what a macro in the text can stand in. `tree` is what was parsed from it, untouched,
 * with `before` bytes of something else in front of it. */
void mx_text_contexts(MxTexts *t, MxSource *s, SourceFile *tree, uint32_t before);
/* The one that `piece`, a part of a text that was added, lies in. NULL: none, it was made by the compiler. */
const MxSource *mx_text_of(const MxTexts *t, StrView piece);
SrcLoc mx_loc_behind(const MxTexts *t, StrView piece);
/* The expansion with `piece`, and all in it, got their names from the discriminator `name`: its last letter becomes `_`. */
void mx_text_rename(const MxTexts *t, StrView piece, const char *name);
/* Where an error about a piece belongs: in the file, for an expansion at the use. */
SrcLoc mx_loc(const MxTexts *t, StrView piece);
/* In what a macro made as the body of a function: where the piece begins there. Line 0: it lies in no such text. */
SrcLoc mx_loc_in_body(const MxTexts *t, StrView piece);
/* The discriminator, without its `$s`, of the expansion that a piece lies in. NULL: it lies in a file. */
const char *mx_expansion_of(const MxTexts *t, StrView piece);
/* A piece from its first token to its last, with the blanks and comments that belong to them: what stands before the first
 * back to the token before it, except the rest of that line, and what follows the last on its line. */
StrView mx_whole(const MxSource *s, StrView piece);
/* `"location":...`: where a piece begins, as every message of the plugins has it. NULL for `s`: nowhere. */
void mx_put_location(OneText *t, const MxSource *s, StrView piece);

/* ---- mx_request.c ---- */

typedef enum MxRole {
    MX_EXPRESSION = 0, MX_DECLARATION, MX_ACCESSOR, MX_MEMBER, MX_MEMBER_ATTRIBUTE, MX_PEER, MX_EXTENSION, MX_BODY,
    MX_ROLE_COUNT
} MxRole;
extern const char *const mx_role_names[MX_ROLE_COUNT];       /* as `@attached` and the messages have them */

/* One use of one macro in one role. Every piece is a part of a text that was added, or empty. */
typedef struct MxUse {
    MxRole role;
    const Dcl *macro;
    StrView module, type;              /* what expands it, from `#externalMacro` */
    StrView piece;                     /* `#name(...)`, or the attribute with its `@` */
    StrView whole;                     /* DECLARATION: with the attributes in front of it. Empty: it has none */
    const char *discriminator;         /* makes the names unique that the expansion makes up; also names its text */
    StrView decl;                      /* what the attribute is attached to */
    StrView parent;                    /* MEMBER_ATTRIBUTE: the type or extension around it */
    const char *extended;              /* EXTENSION: the type, as source writes it */
    const char *conformances;          /* EXTENSION and MEMBER: those not there yet, "P, Q". NULL: none */
    uint32_t column;                   /* where on the line of `piece` the expansion stands for the checker; 0: where `piece` does */
} MxUse;

/* The message for it. `configuration` is what one_put_build_configuration wrote. NULL: `why`. */
const char *mx_request(Arena *arena, const MxTexts *texts, const MxUse *use, const char *configuration, const char **why);
/* The name of the member with the answer. */
#define MX_EXPANDED "expandMacroResult"

/* ---- mx_expand.c ---- */

/* What one module knows of plugins: OneModule.macros. Made by the first question. */
struct MxSource;
typedef struct MxModule {
    MxHost *host;
    MxTexts *texts;
    const char *configuration;
    struct MxSource **file_sources;
    uint32_t file_source_count;
    ONE_VEC(MxPrefetchJob) prefetch;
} MxModule;
MxModule *mx_module(OneCx *cx);
void mx_close(OneModule *m);           /* stops the plugins */

/* Collects top-level freestanding macro requests of cx->file, then dispatches them in parallel before mx_expand_file. */
void mx_collect_file(OneCx *cx);
void mx_prefetch_collected(OneCx *cx);
/* Whether a plugin expands the macro. */
bool mx_expands(OneCx *cx, const Dcl *macro);
/* Expands the attached macros and those that declare something in the file cx->file. The names of the module have to be
 * entered. What a plugin makes is put into the tree; what makes a use impossible is a refusal at the use. */
bool mx_expand_file(OneCx *cx);
/* Asks for one use. The text has been entered, with `head` in front of it and `tail` behind, and is parsed as a file.
 * NULL: refused. */
SourceFile *mx_expand_use(OneCx *cx, const MxUse *use, const char *head, const char *tail);
/* Once all declarations are entered: asks the checker which macro each `#name(...)` of the file cx->file means, and takes
 * away what the others have made, and the use. */
bool mx_choose(OneCx *cx);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_MX_H */

/* c_words.h: how the words of an Objective-C name become a Swift name.
 *
 * Swift leaves out of a name what the types beside it say already: `stringByAppendingString:` of a string that takes a
 * string is `appending(_:)`. The rules are those of the stock importer; the oracle over the SDK is what shows that they
 * are the same (tests/one/P06/test_words.c, tests/objc_oracle.c). Pure text, nothing here knows a declaration. */
#ifndef RAPIDC_ONE_C_WORDS_H
#define RAPIDC_ONE_C_WORDS_H

#include "one.h"

typedef enum CwPart { CW_UNKNOWN = 0, CW_PREPOSITION, CW_VERB, CW_GERUND } CwPart;

/* What a type is called in this respect. */
typedef struct CwType {
    StrView name;
    StrView element;               /* of a collection: the name of what is in it */
    bool has_default, is_bool, is_function;
} CwType;

/* The properties of the class and of those above it. */
typedef struct CwProperties {
    bool (*has)(void *ctx, StrView name);
    void *ctx;
} CwProperties;

typedef struct CwNames {
    StrView base, *args;           /* changed in place; an empty argument has no label */
    uint32_t arg_count;
} CwNames;

typedef struct CwCall {
    StrView first_param;           /* its name in the header */
    CwType result, context;        /* the class around the member */
    const CwType *params;
    uint32_t param_count;
    bool returns_self, is_property, is_async;
    uint32_t handler;              /* of an async form: the place of the completion handler */
    StrView handler_name;          /* the piece of the selector in front of it */
    const CwProperties *properties; /* or NULL */
} CwCall;

void cw_omit(Arena *arena, CwNames *names, const CwCall *call);

CwPart cw_part(StrView word);
StrView cw_first(StrView name);
StrView cw_last(StrView name);
bool cw_same(StrView a, StrView b);                            /* but for the case of the first letter */
bool cw_starts(StrView name, StrView word);                    /* likewise */
StrView cw_lower_word(Arena *arena, StrView name);             /* URLFor stays, Name becomes name */
StrView cw_lower_initials(Arena *arena, StrView name);         /* URLFor becomes urlFor */
StrView cw_sentence(Arena *arena, StrView name);               /* the first letter is large */
/* `loadWithCompletionHandler` without what says that there is one. False: it does not end like that. */
bool cw_strip_handler(StrView name, StrView *out);
/* The end of the word that starts at `at`. */
uint32_t cw_word_end(StrView name, uint32_t at);

#endif /* RAPIDC_ONE_C_WORDS_H */

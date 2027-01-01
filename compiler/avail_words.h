/*
 * avail_words.h: what `@available(...)`, `#available(...)` and `#unavailable(...)` say about the platform that is built
 * for. The checker and the later stages both ask here, so that they cannot read the same words differently.
 *
 * Versions are major << 16 | minor << 8 | patch. Platform numbers match LC_BUILD_VERSION.
 */
#ifndef RAPIDC_AVAIL_WORDS_H
#define RAPIDC_AVAIL_WORDS_H

#include "ast.h"

typedef struct AvailTarget {
    uint32_t platform;             /* 0: not known, and nothing can be said */
    uint32_t min_os;
    uint32_t language_mode;        /* 4, 5, or 6 */
    uint32_t language_mode_minor;  /* 2 for 4.2, 0 otherwise */
} AvailTarget;

typedef struct Avail {
    uint32_t introduced;           /* 0: always there */
    uint32_t obsoleted;            /* gone from this version on; 0: never */
    bool nowhere;                  /* `*, unavailable`, or not in this version of the language */
    bool not_here;                 /* unavailable on this platform */
} Avail;

/* All attributes of one declaration together. False if they say nothing about this platform. */
bool avail_of_attributes(const AstAttrList *attrs, const AvailTarget *target, Avail *out);

/* Cannot be used by anything that runs on every system that is built for, whatever a condition asks before. */
bool avail_is_gone(const Avail *a, const AvailTarget *target);

/* An older language mode can still use a declaration that the image marks obsolete. */
struct SdkImage;
struct SdkDecl;
bool avail_image_gone(struct SdkImage *image, uint32_t id, const struct SdkDecl *decl, const AvailTarget *target);

/* The version of our platform that a condition asks for, 0 if it leaves the platform to the `*`. Only `#available` has a
 * `*`, which tells it from `#unavailable`. False: a word in it is not known. */
bool avail_of_condition(StrView text, const AvailTarget *target, uint32_t *version, bool *has_star);

/* Whether the word names the whole family of supported platforms. */
bool avail_is_family(StrView name);

/* Whether a list like that of `@_originallyDefinedIn(module: "M", macOS 14, iOS 17)` names the platform that is built for. */
bool avail_names_platform(StrView text, const AvailTarget *target);

#endif

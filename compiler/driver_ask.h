/*
 * driver_ask.h: the questions that a build tool asks before it builds: which compiler is this, and what does it know of a
 * target. The answers have the form of the stock compiler, so that tools can read them.
 */
#ifndef RAPIDC_DRIVER_ASK_H
#define RAPIDC_DRIVER_ASK_H

#include "arena.h"
#include "../sdk/target.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef enum AskSystem {
    ASK_MACOS = SDK_MACOS, ASK_IOS = SDK_IOS, ASK_IOS_SIMULATOR = SDK_IOS_SIM,
    ASK_TVOS = SDK_TVOS, ASK_TVOS_SIMULATOR = SDK_TVOS_SIM
} AskSystem;

typedef struct AskTarget {
    const char *triple;         /* as it was given; NULL: this Mac */
    AskSystem system;
    uint32_t min_os;            /* 0xXXXXYYZZ, 0 if the triple has none */
    const char *sdk;            /* the root, or NULL */
} AskTarget;

/* The version of this Mac as 0xXXXXYYZZ, 0 if it is not known. */
uint32_t ask_this_mac(void);

/* Architecture and vendor shared by generated triples and target queries. */
const char *ask_target_prefix(void);

/* The answer to -version. It names this Mac whatever the target is, as the stock compiler does. */
void ask_version(FILE *out);

/* The answer to -print-target-info, as JSON. False: nothing is known of this target. */
bool ask_target_info(Arena *arena, FILE *out, const AskTarget *target);

/* The version of the Swift runtime that a system has, times 100: 510 is 5.10. */
unsigned ask_runtime(AskSystem system, uint32_t min_os);

#endif /* RAPIDC_DRIVER_ASK_H */

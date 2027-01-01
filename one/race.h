/*
 * race.h: data races that the types and declarations show. Regions of values are in ir_region.h, whether a type is
 * Sendable in dcl_sendable.h. The one place that says from which language mode on something is an error.
 */
#ifndef RAPIDC_ONE_RACE_H
#define RAPIDC_ONE_RACE_H

#include "dcl_sendable.h"
#include "tt.h"

typedef enum RaceId {
#define RACE(ID, from, text) RACE_##ID,
#include "race_messages.def"
    RACE_ID_COUNT
} RaceId;

/* Is it an error in this build? */
bool race_counts(const OneCx *cx, RaceId id);
/* The program is wrong: false, and the file goes to no other backend (OneCx.has_race). True if it does not count. */
bool race_error(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc);
/* A fact is missing that decides whether there is such an error. */
bool race_unknown(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc, const char *what);
/* The same, by what is known of a type: `s` comes from dcl_sendable. A type whose module is imported with
 * @preconcurrency is excused. */
bool race_type(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc, DclSendable s);
/* Stored globals and statics, and what a type that states Sendable is made of. */
bool race_declarations(OneCx *cx, const TtFile *file);
/* What attributes, modifiers and overriding say about actors has to fit together. */
bool race_attributes(OneCx *cx, const TtFile *file);
/* The same for one variable or function inside a body. */
bool race_local(OneCx *cx, const Dcl *d);
/* Where a closure names one of its captures first. */
SrcLoc race_first_use(const TtBody *body, const TtCapture *capture);
/* `[weak x]` in the capture list of `body` or of a closure around it, and nobody writes x: it counts like a value (measured). */
bool race_is_kept(const TtBody *body, const Dcl *var);
/* What closures and local functions that are @Sendable capture. */
bool race_bodies(OneCx *cx, const TtFile *file);

#endif

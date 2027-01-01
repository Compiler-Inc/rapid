/* race_policy.c: which data race is an error, in which mode, and for whose types. See race.h. */
#include "race.h"

static const struct { uint8_t from; const char *id, *text; } messages[RACE_ID_COUNT] = {
#define RACE(ID, from, text) [RACE_##ID] = {from, #ID, text},
#include "race_messages.def"
};

bool race_counts(const OneCx *cx, RaceId id) { return cx->options->language_mode >= messages[id].from; }

bool race_error(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc) {
    if (!race_counts(cx, id)) return true;
    cx->has_race = true;
    return one_refuse(cx, stage, ONE_WHY_SOURCE, ONE_CAP_ISOLATION, loc, "%s [%s]", messages[id].text, messages[id].id);
}

bool race_unknown(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc, const char *what) {
    if (!race_counts(cx, id)) return true;
    return one_refuse(cx, stage, ONE_WHY_UNKNOWN, ONE_CAP_ISOLATION, loc, "%s, so it is not known whether %s", what,
                      messages[id].text);
}

bool race_type(OneCx *cx, OneStage stage, RaceId id, SrcLoc loc, DclSendable s) {
    if (s.answer == TY_YES || !race_counts(cx, id)) return true;
    if (s.answer == TY_CANNOT_TELL) return race_unknown(cx, stage, id, loc, "it cannot be told if a type is Sendable");
    const TyAnswer excused = dcl_is_excused(cx, s.part);
    if (excused == TY_YES) return true;
    return excused == TY_NO ? race_error(cx, stage, id, loc)
                            : race_unknown(cx, stage, id, loc, "it cannot be told which import brings in a type");
}

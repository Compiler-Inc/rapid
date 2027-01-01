/*
 * instrument_options.h: the options that add something to the code: counters for coverage, checks of the sanitizers.
 * One owner for what they are called, which of them go together, and for the words of a refusal. Where the stock
 * compiler refuses one, the words are its own.
 */
#ifndef RAPIDC_INSTRUMENT_OPTIONS_H
#define RAPIDC_INSTRUMENT_OPTIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SANITIZE_ADDRESS = 1u << 0, SANITIZE_THREAD = 1u << 1, SANITIZE_UNDEFINED = 1u << 2 };

typedef struct InstrumentOptions {
    bool counters;          /* -profile-generate */
    bool map;               /* -profile-coverage-mapping: where in the source each counter counts. Without counters
                             * nothing is written */
    uint8_t sanitize;       /* SANITIZE_UNDEFINED changes nothing in the code of Swift, only what is linked */
    uint8_t unavailable;    /* asked for, and the toolchain has it for no platform: 1 fuzzer, 2 scudo */
    bool sanitize_coverage; /* -sanitize-coverage=, which needs a sanitizer */
    const char *missing;    /* an option of the stock compiler that is not built yet */
} InstrumentOptions;

typedef enum InstrumentAnswer {
    INSTRUMENT_OTHER = 0,   /* not one of these options */
    INSTRUMENT_TAKEN,
    INSTRUMENT_WRONG,       /* `why` has the message */
} InstrumentAnswer;

/* Reads one option, all but its separate argument. The text of `option` has to live as long as `o`. */
InstrumentAnswer instrument_take(InstrumentOptions *o, const char *option, char *why, size_t cap);

/* After all options, since the target may come last. False: this combination is refused, `why` has the message. */
bool instrument_settle(const InstrumentOptions *o, const char *triple, bool is_device, char *why, size_t cap);

/* Whether the code differs from that without these options. Only the new path can write it then. */
static inline bool instrument_changes_code(const InstrumentOptions *o) {
    return o->counters || (o->sanitize & (SANITIZE_ADDRESS | SANITIZE_THREAD)) != 0;
}

#endif /* RAPIDC_INSTRUMENT_OPTIONS_H */

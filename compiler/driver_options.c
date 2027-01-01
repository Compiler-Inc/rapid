/* driver_options.c: see the header. */
#include "driver_options.h"

#include <string.h>

#define FLAG OPTION_FLAG
#define SEPARATE OPTION_SEPARATE
#define JOINED OPTION_JOINED
#define EITHER OPTION_EITHER
#define PAIR OPTION_PAIR
#define DRIVER OPTION_DRIVER
#define FRONTEND OPTION_FRONTEND
#define BOTH OPTION_BOTH
#define OWN OPTION_OWN

static const OptionRow k_rows[] = {
#define TAKE(name, form, where, id) {name, form, where, OPTION_TAKE, OPTION_##id, ""},
#define IDLE(name, form, where, why) {name, form, where, OPTION_IDLE, 0, why},
#define REFUSE(name, form, where, why) {name, form, where, OPTION_REFUSE, 0, why},
#include "driver_options.def"
};
enum { ROWS = sizeof(k_rows) / sizeof(k_rows[0]) };

const OptionRow *option_rows(size_t *count) {
    *count = ROWS;
    return k_rows;
}

/* The line whose name is the first `n` bytes of `word`. */
static const OptionRow *named(const char *word, size_t n) {
    size_t low = 0, high = ROWS;
    while (low < high) {
        const size_t middle = low + (high - low) / 2;
        const OptionRow *row = &k_rows[middle];
        int order = strncmp(row->name, word, n);
        if (!order && row->name[n]) order = 1;
        if (!order) return row;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return NULL;
}

const OptionRow *option_find(const char *word, unsigned where, const char **joined) {
    *joined = NULL;
    const size_t length = strlen(word);
    for (size_t n = length; n > 1; n--) {
        const OptionRow *row = named(word, n);
        if (!row || !(row->where & where)) continue;
        const bool holds = row->form == OPTION_JOINED || row->form == OPTION_EITHER;
        if (n < length ? !holds : false) continue;
        if (n < length || row->form == OPTION_JOINED) *joined = word + n;
        return row;
    }
    return NULL;
}

OptionAnswer option_next(char *const *words, size_t count, size_t *at, unsigned where, OptionWord *out) {
    const char *word = words[(*at)++];
    *out = (OptionWord){.text = word};
    if (word[0] != '-' || !word[1]) return OPTION_INPUT;
    out->row = option_find(word, where, &out->value);
    if (!out->row) return OPTION_UNKNOWN;
    if (out->row->form == OPTION_FLAG || out->value) return OPTION_READ;
    const size_t values = out->row->form == OPTION_PAIR ? 2 : 1;
    if (count - *at < values) return OPTION_NO_VALUE;
    out->value = words[(*at)++];
    if (values == 2) out->second = words[(*at)++];
    return OPTION_READ;
}

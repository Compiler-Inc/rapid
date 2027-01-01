/* attr_words.c: see attr_words.h. */
#include "attr_words.h"

#include <string.h>

static const struct Word {
    const char *name;
    uint8_t length, state;
} k_words[] = {
#define READ ATTR_READ
#define STORED ATTR_STORED
#define NOTHING ATTR_NOTHING
#define NOBODY ATTR_NOBODY
#define ONE_ATTR(name, state) {#name, sizeof(#name) - 1, state},
#include "attr_words.def"
#undef ONE_ATTR
#undef READ
#undef STORED
#undef NOTHING
#undef NOBODY
};

enum { WORDS = sizeof k_words / sizeof k_words[0] };

const char *attr_word_at(uint32_t index) { return index < WORDS ? k_words[index].name : NULL; }

AttrWord attr_word(StrView name) {
    if (name.len < 2 || name.ptr[0] != '@') return ATTR_NO_WORD;
    const char *text = name.ptr + 1;
    uint32_t length = 0;
    while (length < name.len - 1 && text[length] != '(' && text[length] != ' ') length++;
    uint32_t low = 0, high = WORDS;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const struct Word *w = &k_words[middle];
        int order = memcmp(w->name, text, length < w->length ? length : w->length);
        if (!order) order = (w->length > length) - (w->length < length);
        if (!order) return (AttrWord)w->state;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    return ATTR_NO_WORD;
}

/*
 * damage.h: spoils a text a little, always in the same way for the same number. For test_lower --damage and test_emit --damage.
 */
#ifndef P44_DAMAGE_H
#define P44_DAMAGE_H

#include "one.h"

#include <string.h>

static uint32_t damage_next(uint64_t *state) {
    *state = *state * 6364136223846793005u + 1442695040888963407u;
    return (uint32_t)(*state >> 33);
}

static bool damage_is_word(char c) {
    return c == '_' || c == '$' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

/* A word that begins at or behind a random place. */
static size_t damage_word(const char *text, size_t size, uint64_t *state, size_t *length) {
    size_t at = damage_next(state) % size, end;
    while (at < size && !damage_is_word(text[at])) at++;
    while (at && damage_is_word(text[at - 1])) at--;
    for (end = at; end < size && damage_is_word(text[end]); end++) {}
    *length = end - at;
    return at;
}

/* A copy with one to three changes: a word becomes another word of the text, a line disappears or comes twice, a character
 * changes, or the text ends early. */
static const char *damage(Arena *arena, const char *text, uint32_t number) {
    uint64_t state = number * 0x9e3779b97f4a7c15u + 1;
    size_t size = strlen(text);
    for (uint32_t left = 1 + damage_next(&state) % 3; left && size > 1; left--) {
        const uint32_t how = damage_next(&state) % 16;
        size_t from = damage_next(&state) % size, to = from + 1, put = 0;
        const char *by = text;
        if (how < 9) {
            by = text + damage_word(text, size, &state, &put);
            size_t length;
            from = damage_word(text, size, &state, &length);
            to = from + length;
        } else if (how < 13) {
            while (from && text[from - 1] != '\n') from--;
            while (to < size && text[to - 1] != '\n') to++;
            by = text + from;
            put = how < 11 ? 0 : 2 * (to - from);
        } else if (how < 15) {
            static const char signs[] = "(){}<>\"@$%:,=0 9";
            by = signs + damage_next(&state) % 16;
            put = 1;
        } else to = size;
        char *out = ONE_NEW_N(arena, char, size + put + 1);
        memcpy(out, text, from);
        if (how >= 11 && how < 13) {
            memcpy(out + from, by, to - from);
            memcpy(out + to, by, to - from);
        } else memcpy(out + from, by, put);
        memcpy(out + from + put, text + to, size - to);
        size += put - (to - from);
        out[size] = '\0';
        text = out;
    }
    return text;
}

#endif /* P44_DAMAGE_H */

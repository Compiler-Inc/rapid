/* json_cursor.h: walks a JSON text that is in memory. For small or mapped files; sdk_json.c
 * reads streams. A cursor that met bad input has `bad` set, and every call then returns false. */
#ifndef JSON_CURSOR_H
#define JSON_CURSOR_H

#include "../compiler/arena.h"

typedef struct JsonCursor {
    const char *p, *end;
    Arena *arena;                /* strings with escapes are written out here */
    bool bad;
} JsonCursor;

JsonCursor json_cursor(Arena *arena, const char *text, size_t size);
char json_peek(JsonCursor *j);   /* first character of the next value or bracket; 0 at the end */
bool json_enter(JsonCursor *j, char open);            /* takes '{' or '[' */
bool json_next_key(JsonCursor *j, StrView *key);      /* false: the object ended */
bool json_next_item(JsonCursor *j);                   /* false: the array ended */
bool json_string(JsonCursor *j, StrView *out);
bool json_scalar(JsonCursor *j, StrView *out);        /* number, true, false or null, as text */
bool json_skip(JsonCursor *j);                        /* any value */

#endif

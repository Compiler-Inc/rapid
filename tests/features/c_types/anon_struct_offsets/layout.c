#include "bridge.h"

struct WithAnonStruct make_anon_struct(void) {
    struct WithAnonStruct s = { .a = 11, .b = 22, .c = 33 };
    return s;
}

struct WithTrailingPadAnon make_trailing_pad(void) {
    struct WithTrailingPadAnon s = { .a = 44, .b = 5, .c = 6 };
    return s;
}

void fill_aligned_anon(struct WithAlignedAnon *out) {
    out->a = 7;
    out->c = 8;
}

struct WithPackedAnon make_packed_anon(void) {
    struct WithPackedAnon s = { .a = 9, .b = 1000, .c = 2000 };
    return s;
}

int32_t check_anon_struct(struct WithAnonStruct s) {
    return s.a * 100 + s.b * 10 + s.c;
}

int32_t check_trailing_pad(struct WithTrailingPadAnon s) {
    return s.a * 100 + s.b * 10 + s.c;
}

int32_t check_aligned_anon(struct WithAlignedAnon s) {
    return s.a * 10 + s.c;
}

int32_t check_packed_anon(struct WithPackedAnon s) {
    return s.a + s.b + s.c;
}

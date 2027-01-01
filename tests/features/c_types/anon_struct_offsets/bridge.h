#include <stdint.h>

struct WithAnonStruct {
    struct { int32_t a; int32_t b; };
    int32_t c;
};

struct WithAnonStructMid {
    int32_t x;
    struct { int32_t a; int32_t b; };
    int32_t c;
};

struct WithNestedAnon {
    struct {
        struct { int32_t a; int32_t b; };
        int32_t c;
    };
    int32_t d;
};

struct WithPaddedAnon {
    struct { int8_t a; int32_t b; };
    int32_t c;
};

struct WithTrailingPadAnon {
    struct { int32_t a; int8_t b; };
    int8_t c;
};

struct WithAlignedAnon {
    struct { int8_t a; } __attribute__((aligned(8)));
    int8_t c;
};

#pragma pack(push, 1)
struct WithPackedAnon {
    struct { int8_t a; int32_t b; };
    int32_t c;
};
#pragma pack(pop)

struct WithAnonStruct make_anon_struct(void);
struct WithTrailingPadAnon make_trailing_pad(void);
void fill_aligned_anon(struct WithAlignedAnon *out);
struct WithPackedAnon make_packed_anon(void);
int32_t check_anon_struct(struct WithAnonStruct s);
int32_t check_trailing_pad(struct WithTrailingPadAnon s);
int32_t check_aligned_anon(struct WithAlignedAnon s);
int32_t check_packed_anon(struct WithPackedAnon s);

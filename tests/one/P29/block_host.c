#include <Block.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

typedef uint64_t Word;
typedef struct { Word a, b, c; } Big;
typedef Word (^Transform)(Word, double);
typedef Big (^Fold)(Word, Word, Word, Word, Word, Word, Word, Big, Word, double);

extern Word probe_block_chain(Transform, Transform, Word, double);
extern Big probe_block_record(Word, Word, Word, Word, Word, Word, Word, Big, Fold, Word, double);

static void exercise(Word bias) {
    __block unsigned trace = 0;
    Transform add = ^Word(Word x, double tag) {
        CHECK(tag == -3.25);
        trace = trace * 10 + 1;
        return x + bias;
    };
    Transform triple = ^Word(Word x, double tag) {
        CHECK(tag == -3.25);
        trace = trace * 10 + 2;
        return x * 3;
    };
    CHECK(probe_block_chain(add, triple, 11, -3.25) == (11 + bias) * 3 + bias);
    CHECK(trace == 121);
    trace = 0;

    /* Copy the enclosing block with both captured blocks and reenter
     * generated code with their order reversed during the record call. */
    Fold fold = ^Big(Word a, Word b, Word c, Word d, Word e, Word f, Word g,
                     Big input, Word tail, double tag) {
        CHECK(a == 1 && b == 2 && c == 3 && d == 4 && e == 5 && f == 6 && g == 7);
        CHECK(input.a == 19 && input.b == UINT64_MAX && input.c == bias);
        CHECK(tail == 97 && tag == -3.25);
        Word nested = probe_block_chain(triple, add, input.a, tag);
        return (Big){nested, input.c ^ tail, input.b - g};
    };
    Fold copied = Block_copy(fold);
    CHECK(copied);
    Big r = probe_block_record(1, 2, 3, 4, 5, 6, 7, (Big){19, UINT64_MAX, bias}, copied, 97, -3.25);
    Block_release(copied);
    CHECK(trace == 212);
    CHECK(r.a == (19 * 3 + bias) * 3 && r.b == (bias ^ 97) && r.c == UINT64_MAX - 7);
}

int main(void) {
    exercise(17);
    exercise(UINT64_C(0xfeed2026bcab129d));
    puts("P29 captured blocks, nested calls and indirect results passed");
    return 0;
}

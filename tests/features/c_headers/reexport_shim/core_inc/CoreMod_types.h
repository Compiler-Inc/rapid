#ifndef CORE_MOD_TYPES_H
#define CORE_MOD_TYPES_H

#include <stdint.h>

#if defined(__AARCH64EL__) || defined(__x86_64__)
typedef uint64_t item_word_t;
#else
#error "Expected 64-bit little-endian target macro"
#endif

#define CORE_TAG 42

typedef struct item_box_st ItemBox;

struct item_box_st {
    item_word_t value;
};

#endif

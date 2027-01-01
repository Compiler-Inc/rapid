#ifndef INT128_STRUCT_H
#define INT128_STRUCT_H

#include <stdint.h>

typedef __uint128_t WideU128;

typedef struct { __uint128_t value; } _i128_dword __attribute__((swift_name("DoubleWord")));
typedef struct { __int128_t value; } _i128_sdword __attribute__((swift_name("SignedDoubleWord")));
typedef struct { unsigned __int128 value; } _i128_udword __attribute__((swift_name("UDoubleWord")));
typedef struct { __int128 value; } _i128_idword __attribute__((swift_name("IDoubleWord")));
typedef struct { uint64_t a; __uint128_t b; } _i128_mixed __attribute__((swift_name("Mixed128")));
typedef struct { uint8_t tag; _i128_dword word; } _i128_outer __attribute__((swift_name("Outer128")));
typedef struct { __uint128_t arr[2]; } _i128_arr __attribute__((swift_name("Arr128")));
typedef struct { __uint128_t *p; } _i128_ptr __attribute__((swift_name("Ptr128")));
typedef struct { WideU128 value; } _i128_alias __attribute__((swift_name("Alias128")));

_i128_dword i128_make(uint64_t lo, uint64_t hi);
uint64_t i128_lo(_i128_dword d);
uint64_t i128_hi(_i128_dword d);
_i128_sdword i128_make_signed(int64_t lo, int64_t hi);
int64_t i128_signed_hi(_i128_sdword d);
_i128_mixed i128_make_mixed(uint64_t a, uint64_t lo, uint64_t hi);
uint64_t i128_mixed_a(_i128_mixed m);
uint64_t i128_mixed_b_lo(_i128_mixed m);
uint64_t i128_mixed_b_hi(_i128_mixed m);

#endif

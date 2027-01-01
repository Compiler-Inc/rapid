#include "int128_struct.h"

_i128_dword i128_make(uint64_t lo, uint64_t hi) {
  _i128_dword r;
  r.value = ((__uint128_t)hi << 64) | lo;
  return r;
}

uint64_t i128_lo(_i128_dword d) { return (uint64_t)d.value; }
uint64_t i128_hi(_i128_dword d) { return (uint64_t)(d.value >> 64); }

_i128_sdword i128_make_signed(int64_t lo, int64_t hi) {
  _i128_sdword r;
  r.value = ((__int128_t)hi << 64) | (uint64_t)lo;
  return r;
}

int64_t i128_signed_hi(_i128_sdword d) { return (int64_t)(d.value >> 64); }

_i128_mixed i128_make_mixed(uint64_t a, uint64_t lo, uint64_t hi) {
  _i128_mixed m;
  m.a = a;
  m.b = ((__uint128_t)hi << 64) | lo;
  return m;
}

uint64_t i128_mixed_a(_i128_mixed m) { return m.a; }
uint64_t i128_mixed_b_lo(_i128_mixed m) { return (uint64_t)m.b; }
uint64_t i128_mixed_b_hi(_i128_mixed m) { return (uint64_t)(m.b >> 64); }

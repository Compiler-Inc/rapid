#include <simd/simd.h>
#include <stdint.h>
#include <stdbool.h>
typedef struct { float x, y, z, w; } F4;
typedef struct { float x, y, z, w, v; } F5;
typedef struct { double x; float y; } DF;
typedef struct { simd_float4 a, b; } V2;
typedef struct { simd_float2 a; double b; } VD;
typedef struct { simd_float3 a; } V3;
typedef union { float a; float b[3]; } UF;
typedef union { float a; int b; } UI;
typedef struct { float a; int b : 3; } BF;
typedef struct { float a; __attribute__((aligned(16))) float b; } AL;
typedef struct { struct { float a, b; } p; float c[2]; } NF;
typedef struct { _Float16 a, b; } H2;
typedef struct { simd_float4 v; int32_t n; } VI;
typedef struct { simd_float2 a; simd_int2 b; } VM;
typedef struct { char c[3]; } C3;
int8_t r_i8(int8_t a); uint8_t r_u8(uint8_t a); int16_t r_i16(int16_t a); uint16_t r_u16(uint16_t a); bool r_bool(bool a);
F4 r_f4(F4 a); F5 r_f5(F5 a); DF r_df(DF a); V2 r_v2(V2 a); VD r_vd(VD a); V3 r_v3(V3 a); UF r_uf(UF a); UI r_ui(UI a); BF r_bf(BF a); AL r_al(AL a);
NF r_nf(NF a); H2 r_h2(H2 a); VI r_vi(VI a); VM r_vm(VM a); C3 r_c3(C3 a); simd_float4x4 r_mm(simd_float4x4 a);
typedef int16_t W16 __attribute__((swift_wrapper(struct))); W16 r_w16(W16 a);

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
typedef int MyInt; typedef unsigned char MyByte; typedef float MyFloat; typedef long NSInteger2; typedef size_t MySize;
enum RawE { RawEA = 3 }; typedef enum RawE RawT;
#define C_u8 ((uint8_t)3)
#define C_i64 ((int64_t)3)
#define C_u64 ((uint64_t)3)
#define C_iptr ((intptr_t)3)
#define C_ptrd ((ptrdiff_t)3)
#define C_ssize ((ssize_t)3)
#define C_my ((MyInt)3)
#define C_byte ((MyByte)300)
#define C_mysize ((MySize)3)
#define C_ns2 ((NSInteger2)3)
#define C_int ((int)3)
#define C_uint ((unsigned int)3)
#define C_ushort ((unsigned short)3)
#define C_ull ((unsigned long long)3)
#define C_float ((float)3)
#define C_double (double)3
#define C_floatlit ((float)1.5)
#define C_intreal ((int)1.5)
#define C_neg ((int8_t)-1)
#define C_negu ((uint8_t)-1)
#define C_enum ((RawT)3)
#define C_enum2 ((enum RawE)3)
#define C_bool ((bool)1)
#define C_char ((char)3)
#define C_schar ((signed char)200)
#define C_name ((uint8_t)C_int)
#define C_name2 (int)PLAIN
#define PLAIN 9
#define C_ptr ((void *)3)
#define C_ptr0 ((void *)0)
#define C_const ((const int)3)
#define C_not ((uint8_t)~0)
#define C_paren ((uint8_t)(3))
#define C_paren2 (uint8_t)(3)
#define C_two ((uint8_t)3 + 1)
#define C_twice ((uint8_t)(int)3)
#define X_ii (1 + 1)
#define X_iu (1 + 1u)
#define X_ul (1u + 1L)
#define X_lu (1L + 1u)
#define X_il (1 + 1L)
#define X_ill (1 + 1LL)
#define X_lll (1L + 1LL)
#define X_llul (1LL + 1UL)
#define X_ulll (1UL + 1LL)
#define X_ull (1ULL + 1L)
#define X_lull (1L + 1ULL)
#define X_ulull (1UL + 1ULL)
#define X_uull (1u + 1ULL)
#define X_iul (1 + 1UL)
#define X_neg_u (N1 + 1u)
#define N1 -1
#define X_negcmp (N1 < 1u)
#define X_shl_l (1 << 3L)
#define X_shl_big (1 << 40)
#define X_shl31 (1 << 31)
#define X_ushl31 (1u << 31)
#define X_shr (N1 >> 1)
#define X_cast ((uint8_t)3 | 4)
#define CU8 ((uint8_t)3)
#define CU16 ((uint16_t)3)
#define X_cu8 (CU8 | CU8)
#define X_cu816 (CU8 | CU16)
#define X_cu8i (CU8 | 1)
#define X_cu8shl (CU8 << 7)
#define X_divzero (1 / 0)
#define X_div (-7 / 2)
#define X_ndiv (N7 / 2)
#define N7 -7
#define X_mulovf (0x7fffffff * 2)
#define X_subu (1u - 2u)
#define X_ge (3 >= 4)
#define X_ne (3 != 4)
#define X_mod (7 % 4)
#define X_andand (3 && 4)
#define X_oror (0 || 0)
#define X_float (F1 + F1)
#define F1 1.5
#define X_eqf (F1 == F1)
#define X_nopar 1 | 2
#define X_three 1 | 2 | 4
#define X_threep ((1 | 2) | 4)
#define X_nested ((1 << 2) | 1)
#define X_bitand (6 & 3)
#define X_xor (6 ^ 3)
#define X_names (PLAIN * N7)
#define X_bools (X_andand && X_ge)
#define X_boolint (X_andand + 1)
#define X_unk (PLAIN + NOSUCH)
#define U_plus +5
#define U_plusp (+5)
#define U_not !5
#define U_tilde ~5u
#define U_tildel ~0L
#define U_tildeull ~0ULL
#define U_negname -PLAIN
#define U_tildename ~PLAIN
#define U_negp (-(5))
#define U_negneg - -5
#define U_minu -1u
#define U_negf -1.5
#define U_plusf +1.5
#define U_tildef ~1.5
#define U_min64 -9223372036854775807
#define U_neghex -0x80000000
#define L_int 5
#define L_hex 0xff
#define L_hexu 0xffffffffu
#define L_oct 017
#define L_bin 0b11
#define L_char 'a'
#define L_true true
#define L_false false
#define L_TRUE 1
#define L_f 1.5f
#define L_ld 1.5L
#define L_f16 1.5f16
#define L_e 1e10
#define L_ef 1e40f
#define L_max 2147483648
#define L_u 5U
#define L_dot 1.
#define L_enum RawEA
#define L_macro L_int
#define L_paren ((L_int))
#define L_parenn (5)
#define L_parenneg (-5)
#define L_ppp (((5)))
#define S_a "a"
#define S_p ("a")
#define S_nul "a\0b"
#define S_hex "\x41"
#define S_oct "\101"
#define S_uni "\u00e9"
#define S_u16 u"a"
#define S_u32 U"a"
#define S_cat "a" "b"
#define S_bell "\a\b\f\v\e\?"
#define S_bad "\xff"
#define S_raw "tab	x"
#define S_name S_a
#define S_cast (char *)"a"
#define P_attr __attribute__((x))
#define P_self P_self
#define P_a P_b
#define P_b P_a
#define func_name 3
#define var 5
#define Int 7
#define _under 1
#define __dunder 1
#define __TWO 1
#define lower_case 1
#define CU64 ((uint64_t)3)
#define CI64 ((int64_t)3)
#define CI8 ((int8_t)3)
#define CI8N ((int8_t)-3)
#define CU8N ((uint8_t)-3)
#define CU64N ((uint64_t)-3)
#define CSZ ((size_t)3)
#define Y_1 (CU64 << 40)
#define Y_2 (CU64 + 1)
#define Y_3 (1 | CU8)
#define Y_4 (CU8 + 1u)
#define Y_5 (CU8 + 1L)
#define Y_6 (CI8 + 1)
#define Y_7 (CI8 + 1L)
#define Y_8 (CI8N + 1)
#define Y_9 (CI8N + 1L)
#define Y_10 (CU8N + 1)
#define Y_11 (CU64N + 1)
#define Y_12 (CU64N + 1L)
#define Y_13 (CSZ * 2)
#define Y_14 (CSZ * 2L)
#define Y_15 (CI64 - 5)
#define Y_16 (CU64 - 5)
#define Y_17 (CU64 - 5L)
#define Y_18 (CI8N < CU8)
#define Y_19 (N1 < 1UL)
#define Y_20 (N1 + 1UL)
#define Y_21 (N1 + 0UL)
#define Y_22 (N1 + 0L)
#define Y_23 (0u + N1)
#define Y_24 (0UL + N1)
#define Y_25 (N1 / 2u)
#define Y_26 (0x80000000 + N1)
#define Y_27 (X_andand + 1L)
#define Y_28 (1 + X_andand)
#define Y_29 (X_andand & X_andand)
#define Y_30 (X_andand == 1)
#define Y_31 (C_bool | 1)
#define Y_32 (N1 >> 1u)
#define Y_33 (1 << N1)
#define Y_34 (1u << 32)
#define Y_35 (8 >> 40)
#define Y_36 (1L << 64)
#define Y_37 (C_char + 1)
#define Y_38 (0x7fffffff + 1L)
#define Y_39 (1 / 0u)
#define Y_40 (C_my + 1)
#define Y_41 (1 + C_my)
#define Y_42 (C_float + 1)
#define Y_43 (L_f + 1)
#define Y_44 ((MyInt)-2)
#define Y_45 ((uint8_t)300)
#define Y_46 ((int8_t)200)
#define Y_47 ((uint32_t)5000000000)
#define Y_48 ((int)5000000000)
#define Y_49 ((bool)2)
#define Y_50 ((float)-1.5)
#define Y_51 ((double)-3)
#define Y_52 ((float)16777217)
#define Y_53 ((double)0xffffffffffffffff)
#define Y_54 ((MyFloat)3)
#define Y_55 ((int)~0u)
#define Y_56 ((uint64_t)~0)
#define Y_57 ((uint64_t)-1)
#define Y_58 ((int64_t)-1)
#define Y_59 ((int64_t)4294967295)
#define Y_60 ((int64_t)0xffffffff)
#define Y_61 ((char)-1)
#define Y_62 ((unsigned)~0)
#define Y_63 ((size_t)-1)
#define Y_64 (Y_57 >> 1)
#define Y_65 (Y_57 == Y_57)
#define Y_66 ((long)5)
#define Y_67 ((short)-5)
#define Y_68 (((uint8_t)3))
#define Y_69 ((float)1)
#define Y_70 ((double)~1)
#define Y_71 ((float)1.1)
#define Y_72 ((double)1.1f)
#define Y_73 +5u
#define Y_74 ((int)1.0)
#define Y_75 ((CGFloat)1.5)

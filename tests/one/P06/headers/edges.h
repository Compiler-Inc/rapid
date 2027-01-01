#include <stdint.h>
#include <stddef.h>
/* alignment of aliases, packed enums */
typedef uint32_t __attribute__((aligned(1))) una32;
typedef uint32_t __attribute__((aligned(16))) big32;
struct UsesUna { char c; una32 v; };
struct UsesBig { char c; big32 v; };
enum __attribute__((packed)) Tiny { TinyA, TinyB };
struct HasTiny { enum Tiny t; char c; };
struct ZeroBits { char a; int : 0; char b; };
struct ZeroBits2 { char a : 3; long long : 0; char b : 2; };
struct ShortBits { short a : 9; short b : 9; char c; };
struct LongBits { int a : 5; long long b : 60; int c : 3; };
struct Anon { int a; union { int b; float c; }; struct { char d; short e; }; int f; };
union UB { int a : 3; long b; };
struct Outer1 { struct Inner1 { int x; } i; enum InEnum { InA, InB } e; };
struct ArrA { una32 v[3]; char c; };
struct Mixed { char a; struct __attribute__((packed)) { char p; int q; } m; int z; } ;
struct BoolBits { _Bool a : 1; _Bool b : 1; unsigned c : 30; };
struct BB2 { unsigned char a : 4; unsigned int b : 28; unsigned char c; };
struct PtrIn { const char *_Nonnull name; int x; };
struct NestNN { struct PtrIn p; };
struct ArrNN { const char *_Nonnull names[2]; };
/* values */
enum { NegChar = -'\x41', NotHex = !'\x41', InvOct = ~'\101' };
enum { SizeofExpr = sizeof(struct UsesUna), NegSize = -(int)sizeof(int), Cond = 1 ? -1 : 2u };
enum { HexSh = 0x80000000, Oct = 0755, Bin = 0b101, U1 = 1u << 31 };
enum Big64 { Big64A = 0x100000000, Big64B = 1 };
enum BigNeg { BigNegA = -1, BigNegB = 0x100000000 };
enum Char1 : char { Char1A = 'a', Char1B };
enum U64 : uint64_t { U64Max = 0xFFFFFFFFFFFFFFFFull };
enum __attribute__((enum_extensibility(open))) Op64 : uint64_t { Op64Max = 0xFFFFFFFFFFFFFFFFull, Op64One = 1 };
enum { MixUL = 0xffffffffffffffffUL / 2LL > 5 };
#define M_MIX (1UL + 1LL)
#define M_NEGHEX -0x80000000
#define M_CHAR 'a'
#define M_NEGF -1.5
#define M_CASTL ((long)3)
#define M_CASTU ((unsigned)-1)
#define M_CASTT ((size_t)5)
#define M_CASTNEG (int)-5
#define M_SHIFTL (1LL << 40)
#define M_DIV (10 / 3)
#define M_EQ (3 == 3)
#define M_AND (1 && 0)
#define M_NAMEAND (M_DIV && M_EQ)
#define M_XOR (6 ^ 3)
#define M_LE (3 <= 4)
#define M_FL 1.0L
#define M_HEXF 0x1.8p3
#define M_NOT !1
#define M_PLUS +5
#define M_TRUE true
#define M_PAREN2 ((4))
#define M_STRP ("abc")
#define M_U8 u8"abc"
#define M_WIDE L"abc"
#define M_EMPTY ""
#define M_UTF "caf\xc3\xa9"
#define M_UTF2 "café"
#define M_MINUSNAME -M_DIV
#define M_OCT 010
#define M_ULLMAX 18446744073709551615ULL
#define M_MOD (7 % 4)
#define M_ENUMREF Char1A
#define M_FADD (1.5 + 2.5)
#define M_IFADD (1 + 2.5)
#define M_SUBU (1u - 2u)
#define M_ADDOVF (0x7fffffff + 1)
#define M_CHAIN1 M_CHAIN2
#define M_CHAIN2 M_CHAIN3
#define M_CHAIN3 7
#define M_CASTCHAR ((char)65)
#define M_BOOLCAST ((_Bool)1)
#define M_DUP 1
#undef M_DUP
#define M_DUP 2
#define M_GONE 1
#undef M_GONE
#define M_DEPNULL NULL
#define M_FLT -1.5f
#define M_CMPU (1u > 0)
/* repeated and odd declarations */
typedef int Twice; typedef int Twice;
typedef struct UsesUna Again; typedef struct UsesUna Again;
int (paren)(int a);
int (paren2)(int a); int (paren2)(int a);
typedef int (ParenFn)(int);
int use_paren(ParenFn *f);
void with_array(int n, int a[n]);
void fnparam(int cb(int), const int *const *pp, void *const *vp, char **argv);
int *const constptr(void);
extern int *const cptr;
extern const int *pc;
extern volatile int *vol;
extern struct UsesUna arr2[3];
extern int unsized[];
extern char flex2[2][3];
struct SelfRef; typedef struct SelfRef SelfRef; struct SelfRef { SelfRef *n; struct SelfRef **p; const SelfRef *const *q; };
typedef struct Never1 Never1; void takes_never(Never1 *n); 
typedef struct { int a; } TwoA, TwoB, *TwoP;
void two(TwoA a, TwoB b, TwoP p);
typedef enum __attribute__((enum_extensibility(closed))) { TEA = 1, TEB } TE;
typedef enum TagA { TagA1 } TagB; TagB tagb(enum TagA x);
long lng(long a, unsigned long b, long long c, unsigned long long d, signed char e, char f, short g, unsigned h);
void __attribute__((nonnull)) nn_all(int *a, char *b);
void nn_one(int *a, char *b) __attribute__((nonnull(2)));
char *__attribute__((returns_nonnull)) rn(void);
int dollar$name(void);
typedef const char *CStr; void cs(CStr a, const CStr b, CStr _Nonnull c, CStr _Nullable d);
typedef void *VP; typedef const void *CVP; void vps(VP a, CVP b, VP *c, const VP *d);
typedef int Matrix[2][2]; void mat(Matrix m, const Matrix n); struct HM { Matrix m; };
inline int plain_inline(int x) { return x; }
extern inline int ext_inline(int x) { return x; }
static int plain_static(int x) { return x + 1; }
int defined_here(int x);
void avail_new(void) __attribute__((availability(ios, introduced=99.0)));
void avail_old(void) __attribute__((availability(ios, introduced=3.0, deprecated=7.0)));
void avail_dep(void) __attribute__((availability(ios, introduced=3.0, deprecated=9.0)));
void avail_mac(void) __attribute__((availability(macos, unavailable)));
void avail_swift(void) __attribute__((availability(swift, unavailable, message="x")));
void Type(void); void self(int self); void inits(int init, int Any, int protocol, int extension);
struct Type { int Type; int self; int init; int func; int Protocol; };
extern int class, repeat, async, await, some;
struct KW { int class, defer, in, is, let; };
enum __attribute__((enum_extensibility(open))) Kw : int { KwInit, KwSome, KwNil, KwTrue, KwAny, Kw2D, KwType };
enum __attribute__((flag_enum)) Fl : unsigned { FlNone, FlA, FlB, FlAB = 3, FlAlias = 1 };
enum __attribute__((enum_extensibility(open))) Emptyish : int;
enum FwdE : int; void fe(enum FwdE e);

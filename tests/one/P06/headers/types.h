#include <objc/objc.h>
#include <stddef.h>
typedef void (^Blk)(BOOL, int); typedef void (*Fp)(BOOL); typedef BOOL (^BB)(void *); typedef void *Raw0; typedef int *IP0; typedef BOOL Flag; typedef Flag (*FF)(Flag);
typedef int Fun(int); typedef int Arr[2]; typedef struct S1 { int v; } S1; typedef S1 *S1P; typedef enum { X1a, X1b } X1; typedef X1 X1Alias; enum Tag2 { T2a, T2b }; typedef enum Tag2 Tag2T;
struct Later; typedef struct Later { int z; } Later;
struct Hidden; typedef struct Hidden *HiddenRef;
void a1(Blk b, Fp f, BB c, Fun *g, Flag h, Arr *i, S1P j, X1Alias k, enum Tag2 l, Tag2T m, struct Later *n);
Blk a2(void); void (^a3(void))(int); int (*a4(void))(int); Flag a5(void); BOOL a6(void);
extern Blk gb1; extern void (^gb2)(BOOL); extern Fp gf; extern Flag gfl; extern S1P gsp;
struct F1 { Blk b; void (^c)(BOOL); Fp f; Flag g; BOOL h[2]; S1P p; IP0 q; Fun *r; Arr s; int t[2][3]; void *u[2]; const S1 *w; };
void b0(void (^x)(void (^inner)(BOOL), void *p), void (*y)(void (*z)(BOOL)), Blk *bp, Fp *fp, void (^*q)(void));
#pragma clang assume_nonnull begin
typedef void *Raw1; typedef int *IP1; typedef void (^Blk1)(int *);
void b1(Raw0 a, Raw1 b, IP1 *c, int **d, Blk e, Blk1 f, Fp g, int a7[2], char *v[], HiddenRef h, int *(*k)(int *), void (^m)(int *), S1P n, void *_Null_unspecified o, int *_Nullable *_Nonnull p);
Raw1 b2(void); int *b3(void); int **b4(void); Blk b5(void); extern int *b6; extern const char *b7; extern const char *const b8;
struct F2 { int *p; int **q; Raw1 r; Blk b; void (*f)(int *); int *a[2]; struct F2 *next; };
#pragma clang assume_nonnull end
void c1(Raw1 a, IP1 b, Blk1 c, struct F2 d);
struct Bf { unsigned x : 1; unsigned y : 3; enum Tag2 z : 2; unsigned char w; long long big : 40; };
typedef struct { S1 s; X1 e; } Outer; typedef struct { int q; } *OnlyPtr; struct Rec { struct Rec *self; struct Other *o; };
typedef union { int i; struct { short lo, hi; } parts; } Un;
typedef __attribute__((aligned(16))) struct { char c; } Al; struct __attribute__((packed)) Pk { char c; int i; }; 
#pragma pack(push, 2)
struct Pp { char c; int i; double d; };
#pragma pack(pop)
enum { KA = 1u, KB = 2 }; enum { KC = 3000000000 }; enum { KD = -1, KE = 0x7fffffff };
enum Dup { DupA, DupB = DupA, DupC = 5 }; typedef enum { Aa = 1 << 2, Bb = Aa | 3, Cc = sizeof(int), Dd = (int)3.7, Ee = (char)300 , Ff = Aa ? 7 : 8 } Ex;
enum __attribute__((enum_extensibility(open))) kThing : int { kThingOne, kThingTwo }; enum __attribute__((enum_extensibility(open))) Shape : int { ShapesRound, ShapesFlat };
enum __attribute__((enum_extensibility(open))) TypeX : int { TypeXOne = 1, TypeXTwo, kTypeXThree }; enum __attribute__((enum_extensibility(open))) XKind : int { XKindType, XKindProtocol, XKindA_B, XKindNone };
enum __attribute__((flag_enum)) JustFlag : unsigned { JustFlagA = 1 }; enum __attribute__((flag_enum,enum_extensibility(closed))) CF : unsigned { CFOne = 1, CFTwoWords = 2 , CFAll = 3};
void clash(int a, int a_, int class, int $d, int); void Tagx(void); int S1x; void var2(int n, ...); double _Complex cx(void); long double ld(long double x); __int128 i128(void); _Float16 half16(void); unsigned char uc(void);
extern const S1 cs1; extern const int ca[2][2]; extern volatile int vi; extern const void *cv; static const double sd = 2.5; static const char *const ss = "x"; static const unsigned long sul = 3; extern const BOOL cb;

/* Names, macros, functions with bodies, constants. */
#include <stddef.h>
#include <stdint.h>
#define COUNT 42
#define COUNT_U 42U
#define COUNT_L 42L
#define COUNT_UL 42UL
#define COUNT_LL 42LL
#define BIG 0xFFFFFFFF
#define HUGE_ONE 5000000000
#define ALL_BITS 0xFFFFFFFFFFFFFFFF
#define RATIO 1.5
#define RATIO_F 1.5f
#define TITLE "abc"
#define TITLE_NL "a\n\"b\""
#define NEGATIVE -7
#define INVERTED ~7
#define PARENS (9)
#define CAST ((uint8_t)3)
#define SHIFTED (1u << 3)
#define SUM COUNT + 3
#define BOTH (COUNT | NEGATIVE)
#define COMPARED (COUNT > 3)
#define ALIAS_OF COUNT
#define THREE_TERMS (1 + 2 + 3)
#define TWO_STRINGS "a" "b"
#define SIZE sizeof(int)
#define EMPTY
#define CALLS(x) (x + 1)
#define A_TYPE int

static inline int twice(int v) { return v * 2; }
static inline uint8_t low(uint32_t value) { if (value > 255) { return 255; } return (uint8_t)value; }
static __inline__ __attribute__((always_inline)) void nothing(void) {}
int add(int a, int b);
int no_names(int, double);
void quiet(void);
void fill(void *to, const void *from, size_t n);
void renamed_thing(int a) __attribute__((swift_name("thing(a:)")));
int renamed_more(int a, int b, int in) __attribute__((swift_name("more(_:with:in:)")));
void stops(void) __attribute__((noreturn));
int prints(const char *format, ...);
int labelled(int class, int self, int for_) __asm("_labelled_v2");
void gone(void) __attribute__((unavailable));
int first(void), second(int x);
int64_t sizes(int8_t a, uint16_t b, int32_t c, uint64_t d, intptr_t e, uintptr_t f, ptrdiff_t g);

extern int counter;
extern const int shared;
extern const char *message;
extern const char *const fixed_message;
extern uint8_t bytes[4];
static const int answer = 42;
static const double pi_ish = 3.25;
static const uint8_t small = (uint8_t)300;
static const float half = 1 / 2.0f;

enum __attribute__((enum_extensibility(open))) Mode : long { ModeOff, ModeOn = 4, ModeAuto };
typedef enum __attribute__((enum_extensibility(closed))) Side : int { SideLeft, SideRight, SideDefault = SideLeft } Side;
enum __attribute__((flag_enum, enum_extensibility(open))) Opts : unsigned long { OptsNone = 0, OptsBold = 1 << 0, OptsURLThing = 1 << 1 };
enum __attribute__((enum_extensibility(open))) Reply : int {
    ReplyHTTPServer, ReplyIDs, ReplyOK, ReplyX, ReplyDefault, ReplySelf, ReplyFirstOne __attribute__((swift_name("custom")))
};
enum __attribute__((enum_extensibility(open))) Digits : int { Digits1, Digits2 };
enum Color { Red, Green = 5, Blue };
typedef enum { AppleRed = 2, AppleBlue } Apple;
enum { kLoose = 7, kLooser = -1 };
enum { kWide = 3000000000 };

struct Point { int x; double y; };
typedef struct { float width, height; } Size;
struct Node { struct Node *next; const char *name; uint8_t raw[4]; struct Point at; Size size; enum Color color; };
typedef struct Node Node;
struct Unknown;
void take(struct Unknown *hidden, Node *node, const Size *sizes, enum Mode mode, Side side, enum Opts options);
struct Bits { unsigned a : 3, b : 7; unsigned : 0; unsigned char c : 2; long long d : 40; };
struct Tail { int count; int items[]; };
struct Nothing { };
union Value { int i; double d; uint8_t raw[8]; };
struct __attribute__((packed)) Packed { char c; int i; };
struct __attribute__((aligned(16))) Aligned { char c; };
#pragma pack(push, 2)
struct Tight { char c; int i; double d; };
#pragma pack(pop)

enum __attribute__((enum_extensibility(open))) Zebra : int { kFooA, kFooB };
enum __attribute__((enum_extensibility(open))) FileStatuses : int { FileStatusOK, FileStatusLate };
enum __attribute__((enum_extensibility(open))) Entries : int { EntryFirst, EntryLast };
enum __attribute__((enum_extensibility(open))) TableStyleKind : int { TableStylePlain, TableStyleWide };
enum __attribute__((enum_extensibility(open))) Lonely : int { LonelyOne };
enum __attribute__((enum_extensibility(open))) snake_mode : int { snake_mode_off, snake_mode_on };
enum __attribute__((enum_extensibility(open))) Tone : int { TONE_LOW, TONE_HIGH };
enum __attribute__((enum_extensibility(open))) Wide : unsigned char { WideNone = 200, WideAll = 255 };
enum __attribute__((flag_enum)) Colors : int { ColorRed = 1, ColorBlue = 2, ColorURL = 4 };
#include <stdbool.h>
bool flips(bool on, _Bool off);
typedef bool Test(bool);
typedef bool (*Tester)(bool, Test *);
bool runs(Test *test, Tester tester);
int keywords(int inout, int let, int var, int where, int func, int _x);

int repeated(int), repeated(int a);
int repeated(int b);
static inline int later(int);
static inline int later(int z) { return z; }
extern int counter;
#define PICK(a, name) name
#define ADD_ONE(x) (x + 1)
enum { kPicked = PICK(1, ADD_ONE)(4) };
int joined(void) __asm("_" "joined" "_v2");
typedef unsigned char Token[16];
int token_equal(const Token a, Token b);
int twice_back(void) __attribute__((returns_twice));
#pragma STDC FP_CONTRACT OFF
static inline double apart(double a, double b, double c) { return a * b + c; }
#pragma clang fp contract(on)
static inline double fused(double a, double b, double c) { return a * b + c; }
#pragma clang fp contract(fast)
static inline double loose(double a, double b, double c) { return a * b + c; }

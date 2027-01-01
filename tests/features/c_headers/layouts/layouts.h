#include <stdint.h>
#define TIGHT 2
typedef unsigned char bool;
typedef struct { bool on; int after; } Flags;

#pragma pack(push, v2, 1)
struct Tight { char tag; int32_t value; };
#pragma pack(push, 4)
struct Four { char tag; int64_t value; };
#pragma pack(pop, v2)
struct Loose { char tag; int32_t value; };
#pragma pack(TIGHT)
struct Two { char tag; int32_t value; };
#pragma pack(pop)
struct StillTwo { char tag; int32_t value; };
#pragma pack()

struct Outer {
    char tag;
#pragma pack(push, 1)
    struct Inner { char tag; int32_t value; } inner;
#pragma pack(pop)
    int32_t value;
};
struct [[deprecated("by a better one")]] Old { int32_t x; int64_t y; };
struct Named {
    int32_t count __attribute__((swift_name("total")));
    int32_t hidden __attribute__((swift_private));
    int32_t plain;
};
[[nodiscard]] int32_t twice(int32_t x);
Flags flags(void);
struct Tight tight(void);
struct Four four(void);
struct Loose loose(void);
struct Two two(void);
struct StillTwo still_two(void);
struct Outer outer(void);
struct Old *_Nonnull old(void);
struct Named named(void);

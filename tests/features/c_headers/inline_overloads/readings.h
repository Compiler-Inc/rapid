#include <stdbool.h>
#include <stdint.h>

#define CHOICE __attribute__((overloadable))
typedef const bool *_Nonnull Flag;
typedef const uint8_t *_Nonnull Byte;
typedef const long *_Nonnull Count;

static inline CHOICE bool sample(Flag p, int n) { return *p && n > 0; }
static inline uint8_t sample(Byte p, int n) CHOICE { return *p + n; }
static inline CHOICE long sample(Count p) { return *p + 3; }
static inline __attribute__((__overloadable__)) int check_flag(Flag p) {
    return sample(p, 3) ? 14 : 17;
}
static inline int combined(Byte data, Count count) {
    return sample(data, 3) + (int)sample(count);
}

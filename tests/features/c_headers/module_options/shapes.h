#include <TargetConditionals.h>
#ifdef WIDE
typedef long side_t;
#else
typedef char side_t;
#endif
typedef struct { side_t width, height; } Box;
#if TARGET_OS_OSX
typedef struct { long desk; char kind; } Host;
#define HOST_NUMBER 1
#elif TARGET_OS_SIMULATOR
typedef struct { char kind; } Host;
#define HOST_NUMBER 2
#else
#error "no such host"
#endif
enum { unit = UNIT };
Box make_box(side_t width, side_t height);
Host this_host(void);
static inline long area(Box box) { return (long)box.width * box.height * UNIT; }

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
static const int kPart = 11;
static const float kShare = 0.1f;
static const double kThird = 1.0 / 3;
static const bool kReady = true;
const int64_t kLimit = 5000000000;
enum { kScale = (int)(16777217 * 3.0f), kStep = (int)(16777217 + 1.0f) };
#define LARGEST INT_MAX
#define TITLE "a title"
#define QUOTED "with \"quotes\" and \xc3\xa9"
#define RATIO 0.75
#define SHIFTED (1 << 4)
enum Color { Red = 1, Green, Blue = 7 };
typedef enum __attribute__((enum_extensibility(open))) Mode : int32_t { ModeSlow = 3, ModeFast } Mode;
typedef enum __attribute__((flag_enum, enum_extensibility(open))) Parts : uint32_t { PartsHead = 1, PartsTail = 4 } Parts;
enum Color next(enum Color c);
Mode faster(Mode m);

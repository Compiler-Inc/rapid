#include "constants.h"
enum Color next(enum Color c) { return c == Red ? Green : Blue; }
Mode faster(Mode m) { return m + 1; }

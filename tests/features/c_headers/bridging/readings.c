#include "bridge.h"
static int made;
int readings_made(void) { return made; }
Reading make_reading(int32_t x, double y) { made++; return (Reading){x, y}; }
double sum(const Reading *all, int count) { double s = 0; for (int i = 0; i < count; i++) s += all[i].x + all[i].y; return s; }

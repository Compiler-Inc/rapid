#include "shapes.h"
Box make_box(side_t width, side_t height) { return (Box){width, height}; }
Host this_host(void) { return (Host){.kind = HOST_NUMBER}; }

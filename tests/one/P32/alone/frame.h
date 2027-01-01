/* A frame for tests: every value lies in the block whose address the function gets, SLOT bytes apart. */
#ifndef P32_FRAME_H
#define P32_FRAME_H

#include "em.h"

void frame_open(EmFn *e, const char *symbol);
void frame_close(EmFn *e);
/* A type whose metadata is the symbol. If its layout is known, it is that of a word. */
const Ty *frame_type(OneCx *cx, const char *symbol, bool layout_known);

#endif

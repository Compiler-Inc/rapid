/*
 * rt_shape.h — what rt_shape.c and the mangler share about shapes (RtShape in rt_type.h).
 */
#ifndef RT_SHAPE_H
#define RT_SHAPE_H

#include "rt_source.h"

typedef enum { RT_REACH_FILE = 0, RT_REACH_MODULE, RT_REACH_ALL } RtReach;

typedef struct {
    RtShape is;                     /* without its symbol */
    RtReach reach;                  /* the files that can write the same shape */
    const RtType *open;             /* the type with parameter i in place of argument i */
    const RtType *exist;            /* the EXISTENTIAL in it, without the metatypes around it */
    unsigned metatypes;             /* how many */
    RtGenericSig sig;               /* the parameters; nothing is demanded of them */
} RtOpenShape;

/* rt_shape.c. Writes nothing. NULL after a refusal. */
RtOpenShape *rt_open_shape(RtEmit *e, const RtType *t);

/* rt_mangle.c. The order of protocols in types and signatures. */
int rt_proto_order(const RtDecl *a, const RtDecl *b);
const char *rt_shape_symbol(RtEmit *e, const RtOpenShape *s);
/* The text by which the runtime tells that two shapes are the same. */
const char *rt_shape_text(RtEmit *e, const RtOpenShape *s);

/* rt_nominal.c. Who can name `d`. */
RtReach rt_reach(const RtEmit *e, const RtDecl *d);

#endif

/*
 * model.h: a small world for the value handlers: types whose layout is written down by hand, and a frame. The stock
 * compiler on the other side of the test (values.swift) finds out whether what is written here is true.
 */
#ifndef P28_MODEL_H
#define P28_MODEL_H

#include "em_value.h"

enum { MAX_PARTS = 4, MAX_CASES = 6 };

typedef struct Model {
    Ty ty;                          /* first: a Ty of the test is a Model */
    const char *name;
    TlInfo info;
    const Ty *parts[MAX_PARTS]; uint32_t offsets[MAX_PARTS]; uint32_t part_count;
    TlCase cases[MAX_CASES]; uint32_t case_count;
    bool dynamic;                   /* an enum whose layout only the runtime knows */
    const Ty *wrapped, *super;
    DclList fields, case_list;
    const Dcl *decl;
    uint32_t slot;                  /* where the program puts its metadata */
} Model;

extern Model *models[128];
extern uint32_t model_count;
void model_all(OneCx *cx);
const Ty *model(const char *name);
const Dcl *model_case(const Ty *t, uint32_t i);
const Dcl *model_field(const Ty *t, uint32_t i);
extern const Conf conf_p, conf_q, conf_error;     /* tables in slots 100, 101, 102 */
enum { SLOT_P = 100, SLOT_Q, SLOT_ERROR, SLOT_COUNT = 128 };

/* ---- Frame ---- */
EmFn *frame_new(EmModule *em);
void frame_begin(EmFn *e, const char *symbol);    /* x0 and x1 become the values 0 and 1, both addresses */
void frame_end(EmFn *e);                          /* returns what is in the frame's result word */
EmMem frame_result(void);
IrValue *frame_value(EmFn *e, const Ty *t, bool is_addr);
IrValue *frame_stack(EmFn *e, const Ty *t);       /* as alloc_stack gives it */
void frame_room(EmFn *e, EmNeeds needs);           /* before every instruction: what it may use */

#endif /* P28_MODEL_H */

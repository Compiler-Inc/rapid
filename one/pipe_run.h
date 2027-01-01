/*
 * pipe_run.h: what the files of the pipeline (pipe*.c) share. Nobody else includes it.
 */
#ifndef RAPIDC_ONE_PIPE_RUN_H
#define RAPIDC_ONE_PIPE_RUN_H

#include "em.h"
#include "lw.h"
#include "pipe.h"
#include "tq.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The reason that is no obstacle of its own: tools/one_report.c counts it apart. */
#define PIPE_OTHER_FILE "another file of the module is not complete"

/* What is kept of a compiled file until pipe_report_to has written it. */
typedef struct PipeRecord {
    uint32_t file;
    PipeResult result;
    OneRefusals refusals;
    uint8_t cap_used[ONE_CAP_COUNT];
    uint64_t micros[ONE_STAGE_COUNT];
} PipeRecord;

typedef struct PipeModule {
    OneModule m;                       /* first: this is what pipe_open hands out */
    Arena arena;                       /* the module lifetime */
    OneCx opening;
    OneRefusals everywhere;            /* met while no single file was worked on: they count for every file */
    uint8_t used_everywhere[ONE_CAP_COUNT];      /* the same for capabilities */
    bool *unread, any_unread;          /* by file: there is no tree of it */
    bool opened;                       /* went through all steps: the stages may ask about its declarations */
    bool keep_going;                   /* go through all stages after a refusal */
    uint8_t cap_open[ONE_CAP_COUNT];
    const OneInput *inputs;            /* copied; the texts belong to the caller */
    Arena record_arena;
    ONE_VEC(PipeRecord) records;       /* compiled since the last report */
    bool opening_reported;
    struct PipeRun *prepared;          /* canonical bodies shared by output partitions */
    bool prepared_ok;
    uint32_t diagnostic_file;
} PipeModule;
static inline PipeModule *pipe_module(OneModule *m) { return (PipeModule *)(void *)m; }

/* One file on its way through the stages. */
typedef enum PipeFuncState { PIPE_FN_NEW = 0, PIPE_FN_LEFT_OUT, PIPE_FN_READY, PIPE_FN_EMITTED } PipeFuncState;
typedef struct PipeRun {
    PipeModule *p;
    OneCx cx;
    Arena arena, scratch;
    uint64_t last_lap;
    TtFile *tree;
    IrModule *ir;
    CgModule *cg;
    EmModule *em;
    ONE_VEC(uint8_t) func_state;       /* by IrFunc.id */
    ONE_VEC(IrFunc *) ready;           /* verified and initialized, in the order they are emitted */
    uint32_t emitted;                  /* of `ready` */
    uint32_t next_item, next_global, settled;
    bool types_race;                   /* the types show data races already: which values race is not asked then */
    const char *io_why;                /* of PIPE_IO_ERROR */
} PipeRun;

typedef enum PipeUntil { PIPE_UNTIL_TREE = 0, PIPE_UNTIL_RAW, PIPE_UNTIL_CANONICAL, PIPE_UNTIL_CODE } PipeUntil;

void pipe_run_begin(PipeRun *r, PipeModule *p, uint32_t file);
/* Each returns false when nothing further can or should be done; the reasons are in r->cx.refusals. */
bool pipe_run_source(PipeRun *r, PipeUntil until);
bool pipe_run_tree(PipeRun *r, PipeUntil until);       /* r->tree is set */
bool pipe_run_ir(PipeRun *r, PipeUntil until);         /* r->ir is set, its requests are not made yet */
PipeResult pipe_run_write(PipeRun *r, const char *out_path);
void pipe_run_end(PipeRun *r);

/* Puts the reasons into `why`, as many as fit, and says how many are left out. */
void pipe_reasons(const OneRefusals *refusals, char *why, size_t why_size);
void pipe_record(PipeRun *r, PipeResult result);

#ifdef __cplusplus
}
#endif

#endif /* RAPIDC_ONE_PIPE_RUN_H */

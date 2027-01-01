/*
 * conf_pending.c - what conf_*.c needs from rt_type.h and nobody has written yet.
 *
 * Every function here refuses, so a file that needs one of them is not compiled by us. They are weak: the real function
 * takes over when it is linked, and then its line here goes. The file goes with the last one.
 */
#include "rt_type.h"

__attribute__((weak)) bool rt_emit_struct(RtEmit *e, const RtDecl *d) {
    (void)d;
    return rt_refuse(e, "the records of a struct are not written yet");
}

__attribute__((weak)) bool rt_emit_enum(RtEmit *e, const RtDecl *d) {
    (void)d;
    return rt_refuse(e, "the records of an enum are not written yet");
}

__attribute__((weak)) bool rt_emit_value_op(RtEmit *e, RtValueOp op, const RtType *t, int dst, int src, const RtEnv *env) {
    (void)op; (void)t; (void)dst; (void)src; (void)env;
    return rt_refuse(e, "copying and destroying values by type is not written yet");
}

__attribute__((weak)) bool rt_emit_metadata(RtEmit *e, const RtType *t, const RtEnv *env, uint32_t request) {
    (void)t; (void)env; (void)request;
    return rt_refuse(e, "loading metadata is not written yet");
}

__attribute__((weak)) bool rt_emit_witness_table(RtEmit *e, const RtType *t, const RtDecl *proto, const RtEnv *env) {
    (void)t; (void)proto; (void)env;
    return rt_refuse(e, "loading a witness table is not written yet");
}

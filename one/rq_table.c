/*
 * rq_table.c: who makes what is requested (rq.h). One line per kind; the kinds are nowhere else tied to a function.
 */
#include "em.h"
#include "lw.h"

const RqMaker rq_makers[RQ_KIND_COUNT] = {
    /* these make IR */
    [RQ_LIBRARY_BODY]      = {lw_make_library_body, NULL, ONE_CAP_CLIENT_BODIES},
    [RQ_REABSTRACTION]     = {lw_make_reabstraction, NULL, ONE_CAP_CLOSURES},
    [RQ_VTABLE_THUNK]      = {lw_make_vtable_thunk, NULL, ONE_CAP_CLASSES},
    [RQ_WITNESS_THUNK]     = {lw_make_witness_thunk, NULL, ONE_CAP_PROTOCOLS},
    [RQ_ASYNC_DISPATCH]    = {lw_make_async_dispatch, NULL, ONE_CAP_LIBRARY},
    [RQ_CURRY_THUNK]       = {lw_make_curry_thunk, NULL, ONE_CAP_CLOSURES},
    [RQ_OBJC_THUNK]        = {lw_make_objc_thunk, NULL, ONE_CAP_OBJC_CLASSES},
    [RQ_BLOCK_INVOKE]      = {lw_make_block_invoke, NULL, ONE_CAP_OBJC_CALLS},
    [RQ_BLOCK_TO_FUNC]     = {lw_make_block_to_func, NULL, ONE_CAP_OBJC_CALLS},
    [RQ_KEYPATH_ACCESSOR]  = {lw_make_keypath_accessor, NULL, ONE_CAP_KEYPATHS},
    [RQ_BACK_DEPLOY]       = {lw_make_back_deploy, NULL, ONE_CAP_AVAILABILITY},
    [RQ_DEFAULT_ARG]       = {lw_make_default_arg, NULL, ONE_CAP_BASE},
    [RQ_INLINE_C]          = {lw_make_inline_c, NULL, ONE_CAP_INLINE_C},
    /* these write code or records directly */
    [RQ_DISPATCH_THUNK]    = {NULL, em_write_dispatch_thunk, ONE_CAP_LIBRARY},
    [RQ_PARTIAL_APPLY]     = {NULL, em_write_partial_apply, ONE_CAP_CLOSURES},
    [RQ_BOX]               = {NULL, em_write_box, ONE_CAP_CLOSURES},
    [RQ_BLOCK_DESCRIPTOR]  = {NULL, em_write_block_descriptor, ONE_CAP_OBJC_CALLS},
    [RQ_METADATA]          = {NULL, em_write_metadata, ONE_CAP_BASE},
    [RQ_METADATA_ACCESS]   = {NULL, em_write_metadata_access, ONE_CAP_BASE},
    [RQ_WITNESS_TABLE]     = {NULL, em_write_witness_table, ONE_CAP_PROTOCOLS},
    [RQ_WITNESS_TABLE_ACCESS] = {NULL, em_write_witness_table_access, ONE_CAP_PROTOCOLS},
    [RQ_PROTOCOL]          = {NULL, em_write_protocol, ONE_CAP_PROTOCOLS},
    [RQ_OPAQUE_DESCRIPTOR] = {NULL, em_write_opaque_descriptor, ONE_CAP_OPAQUE},
    [RQ_KEYPATH_PATTERN]   = {NULL, em_write_keypath_pattern, ONE_CAP_KEYPATHS},
    [RQ_OBJC_CLASS_REF]    = {NULL, em_write_objc_ref, ONE_CAP_OBJC_CALLS},
    [RQ_OBJC_SELECTOR]     = {NULL, em_write_objc_ref, ONE_CAP_OBJC_CALLS},
    [RQ_OBJC_PROTOCOL]     = {NULL, em_write_objc_ref, ONE_CAP_OBJC_CALLS},
};

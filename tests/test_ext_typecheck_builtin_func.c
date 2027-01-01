/* The functions of the module `Builtin` against the types that the stock compiler prints for them.
 *
 * Without arguments the program checks the lists below. With a file of lines "name<tab>type", or
 * "name<tab>NONE" for a name that the stock compiler refuses, it checks those too: no line may
 * get another type, and no refused name may get one. */
#include "../compiler/typecheck_image.h"

#include <stdio.h>
#include <string.h>

typedef struct Known {
    const char *name, *type;
} Known;

static const Known known[] = {
    {"COWBufferForReading", "(T) -> T"},
    {"addTaskLocalValue", "(Builtin.RawPointer, consuming T) -> Builtin.RawPointer"},
    {"add_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"add_Int64", "(Builtin.Int64, Builtin.Int64) -> Builtin.Int64"},
    {"add_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"add_Vec64xInt64", "(Builtin.Vec64xInt64, Builtin.Vec64xInt64) -> Builtin.Vec64xInt64"},
    {"addressOfBorrow", "(T) -> Builtin.RawPointer"},
    {"addressOfRawLayout", "(__shared T) -> Builtin.RawPointer"},
    {"addressof", "(inout T) -> Builtin.RawPointer"},
    {"alignof", "(T.Type) -> Builtin.Word"},
    {"allocRaw", "(Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"allocVector", "(T.Type, Builtin.Word) -> Builtin.RawPointer"},
    {"allocWithTailElems_1", "(T.Type, Builtin.Word, U.Type) -> T"},
    {"allocWithTailElems_2", "(T.Type, Builtin.Word, U.Type, Builtin.Word, V.Type) -> T"},
    {"allocWithTailElems_3", "(T.Type, Builtin.Word, U.Type, Builtin.Word, V.Type, Builtin.Word, W.Type) -> T"},
    {"and_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"and_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"ashr_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"ashr_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"assert_configuration", "() -> Builtin.Int32"},
    {"assign", "(__owned T, Builtin.RawPointer) -> ()"},
    {"assignCopyArrayBackToFront", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assignCopyArrayFrontToBack", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assignTakeArray", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"assumeAlignment", "(Builtin.RawPointer, Builtin.Word) -> Builtin.RawPointer"},
    {"assumeNonNegative_Int1", "(Builtin.Int1) -> Builtin.Int1"},
    {"assume_Int1", "(Builtin.Int1) -> Builtin.Int1"},
    {"atomicload_acquire_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_monotonic_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_monotonic_volatile_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_seqcst_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_seqcst_Word", "(Builtin.RawPointer) -> Builtin.Word"},
    {"atomicload_seqcst_singlethread_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_seqcst_volatile_singlethread_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicload_unordered_FPIEEE16", "(Builtin.RawPointer) -> Builtin.FPIEEE16"},
    {"atomicrmw_add_acqrel_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_add_seqcst_Int1", "(Builtin.RawPointer, Builtin.Int1) -> Builtin.Int1"},
    {"atomicrmw_add_seqcst_Int64", "(Builtin.RawPointer, Builtin.Int64) -> Builtin.Int64"},
    {"atomicrmw_and_acquire_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_max_acqrel_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_max_seqcst_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_min_release_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_or_acquire_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_sub_acqrel_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_sub_seqcst_Int1", "(Builtin.RawPointer, Builtin.Int1) -> Builtin.Int1"},
    {"atomicrmw_xchg_acquire_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_xor_acqrel_Int128", "(Builtin.RawPointer, Builtin.Int128) -> Builtin.Int128"},
    {"atomicrmw_xor_seqcst_Int1", "(Builtin.RawPointer, Builtin.Int1) -> Builtin.Int1"},
    {"atomicstore_monotonic_FPIEEE16", "(Builtin.RawPointer, Builtin.FPIEEE16) -> ()"},
    {"atomicstore_monotonic_volatile_FPIEEE16", "(Builtin.RawPointer, Builtin.FPIEEE16) -> ()"},
    {"atomicstore_release_FPIEEE16", "(Builtin.RawPointer, Builtin.FPIEEE16) -> ()"},
    {"atomicstore_seqcst_FPIEEE16", "(Builtin.RawPointer, Builtin.FPIEEE16) -> ()"},
    {"atomicstore_unordered_FPIEEE16", "(Builtin.RawPointer, Builtin.FPIEEE16) -> ()"},
    {"autoDiffAllocateSubcontextWithType", "(Builtin.NativeObject, T.Type) -> Builtin.RawPointer"},
    {"autoDiffCreateLinearMapContextWithType", "(T.Type) -> Builtin.NativeObject"},
    {"autoDiffProjectTopLevelSubcontext", "(Builtin.NativeObject) -> Builtin.RawPointer"},
    {"autorelease", "(T) -> ()"},
    {"beginCOWMutation", "(inout T) -> Builtin.Int1"},
    {"beginCOWMutation_native", "(inout T) -> Builtin.Int1"},
    {"bindMemory", "(Builtin.RawPointer, Builtin.Word, T.Type) -> Builtin.Word"},
    {"bitWidth_IntLiteral", "(Builtin.IntLiteral) -> Builtin.Word"},
    {"bitcast_FPIEEE64_Int64", "(Builtin.FPIEEE64) -> Builtin.Int64"},
    {"bridgeFromRawPointer", "(Builtin.RawPointer) -> T"},
    {"bridgeToRawPointer", "(T) -> Builtin.RawPointer"},
    {"buildComplexEqualitySerialExecutorRef", "(T) -> Builtin.Executor"},
    {"buildDefaultActorExecutorRef", "(T) -> Builtin.Executor"},
    {"buildMainActorExecutorRef", "() -> Builtin.Executor"},
    {"buildOrdinarySerialExecutorRef", "(T) -> Builtin.Executor"},
    {"buildOrdinaryTaskExecutorRef", "(T) -> Builtin.Executor"},
    {"canBeClass", "(T.Type) -> Builtin.Int8"},
    {"cancelAsyncTask", "(Builtin.NativeObject) -> ()"},
    {"castBitPatternFromBridgeObject", "(Builtin.BridgeObject) -> Builtin.Word"},
    {"castFromNativeObject", "(__owned Builtin.NativeObject) -> T"},
    {"castReference", "(__owned T) -> U"},
    {"castReferenceFromBridgeObject", "(__owned Builtin.BridgeObject) -> T"},
    {"castToBridgeObject", "(__owned T, Builtin.Word) -> Builtin.BridgeObject"},
    {"castToNativeObject", "(__owned T) -> Builtin.NativeObject"},
    {"classifyBridgeObject",
     "(Builtin.BridgeObject) -> (isObjCObject: Builtin.Int1, isObjCTaggedPointer: Builtin.Int1)"},
    {"cmp_eq_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_eq_Int64", "(Builtin.Int64, Builtin.Int64) -> Builtin.Int1"},
    {"cmp_eq_RawPointer", "(Builtin.RawPointer, Builtin.RawPointer) -> Builtin.Int1"},
    {"cmp_eq_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_ne_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_ne_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_sge_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_sge_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_sgt_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_sgt_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_sle_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_sle_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_slt_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_slt_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_uge_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_uge_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_ugt_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_ugt_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_ule_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_ule_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmp_ult_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"cmp_ult_RawPointer", "(Builtin.RawPointer, Builtin.RawPointer) -> Builtin.Int1"},
    {"cmp_ult_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt1"},
    {"cmpxchg_acqrel_acquire_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_acqrel_acquire_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_acqrel_monotonic_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_acqrel_monotonic_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_acquire_acquire_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_acquire_acquire_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_acquire_monotonic_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_acquire_monotonic_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_monotonic_monotonic_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_monotonic_monotonic_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_release_monotonic_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_release_monotonic_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_seqcst_acquire_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_seqcst_acquire_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_seqcst_monotonic_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_seqcst_monotonic_weak_Int128",
     "(Builtin.RawPointer, Builtin.Int128, Builtin.Int128) -> (Builtin.Int128, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_Int64",
     "(Builtin.RawPointer, Builtin.Int64, Builtin.Int64) -> (Builtin.Int64, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_singlethread_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_volatile_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_weak_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_weak_volatile_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"cmpxchg_seqcst_seqcst_weak_volatile_singlethread_FPIEEE16",
     "(Builtin.RawPointer, Builtin.FPIEEE16, Builtin.FPIEEE16) -> (Builtin.FPIEEE16, Builtin.Int1)"},
    {"condfail", "(Builtin.Int1) -> ()"},
    {"condfail_message", "(Builtin.Int1, Builtin.RawPointer) -> ()"},
    {"conditionallyUnreachable", "() -> Never"},
    {"convertStrongToUnownedUnsafe", "(T, inout U) -> ()"},
    {"convertTaskToJob", "(__owned Builtin.NativeObject) -> Builtin.Job"},
    {"convertUnownedUnsafeToGuaranteed", "(T, inout U) -> V"},
    {"copyArray", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"createAsyncDiscardingTaskInGroup",
     "(Int, Builtin.RawPointer, @escaping () async throws -> ()) -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createAsyncTask", "(Int, @escaping () async throws -> T) -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createAsyncTaskInGroup",
     "(Int, Builtin.RawPointer, @escaping () async throws -> T) -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createDiscardingTask",
     "(Int, Builtin.Executor?, Builtin.RawPointer?, Builtin.Executor?, "
     "consuming (any TaskExecutor)?, Builtin.RawPointer?, sending @escaping () async throws -> ())"
     " -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createTask",
     "(Int, Builtin.Executor?, Builtin.RawPointer?, Builtin.Executor?, "
     "consuming (any TaskExecutor)?, Builtin.RawPointer?, sending @escaping () async throws -> T)"
     " -> (Builtin.NativeObject, Builtin.RawPointer)"},
    {"createTaskGroup", "(T.Type) -> Builtin.RawPointer"},
    {"createTaskGroupWithFlags", "(Int, T.Type) -> Builtin.RawPointer"},
    {"deallocRaw", "(Builtin.RawPointer, Builtin.Word, Builtin.Word) -> ()"},
    {"dereferenceBorrow", "(__shared Builtin.Borrow<T>) -> T"},
    {"destroy", "(T.Type, Builtin.RawPointer) -> ()"},
    {"destroyArray", "(T.Type, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"destroyDefaultActor", "(Builtin.NativeObject) -> ()"},
    {"destroyTaskGroup", "(Builtin.RawPointer) -> ()"},
    {"distributedActorAsAnyActor", "(T) -> any Actor"},
    {"emplace", "(__shared (Builtin.RawPointer) throws(U) -> ()) throws(U) -> T"},
    {"endAsyncLetLifetime", "(Builtin.RawPointer) -> ()"},
    {"endCOWMutation", "(inout T) -> ()"},
    {"errorInMain", "(any Error) -> ()"},
    {"extractFunctionIsolation", "(T) -> (any Actor)?"},
    {"extractelement_Vec16xFPIEEE16_Int32", "(Builtin.Vec16xFPIEEE16, Builtin.Int32) -> Builtin.FPIEEE16"},
    {"fadd_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"fadd_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"fcmp_oeq_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_oeq_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_oge_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_oge_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_ogt_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ogt_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_ole_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ole_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_olt_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_olt_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_one_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_one_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_ord_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ord_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_ueq_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ueq_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_uge_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_uge_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_ugt_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ugt_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_ule_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ule_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_ult_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_ult_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fcmp_une_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_une_Vec16xFPIEEE16", "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16) -> Builtin.Vec16xInt1"},
    {"fcmp_uno_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fcmp_uno_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fdiv_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"fdiv_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"fence_acqrel", "() -> ()"},
    {"fence_acquire", "() -> ()"},
    {"fence_acquire_singlethread", "() -> ()"},
    {"fence_release", "() -> ()"},
    {"fence_seqcst", "() -> ()"},
    {"fence_seqcst_singlethread", "() -> ()"},
    {"fixLifetime", "(T) -> ()"},
    {"flowSensitiveDistributedSelfIsolation", "(T) -> (any Actor)?"},
    {"flowSensitiveSelfIsolation", "(T) -> (any Actor)?"},
    {"fmul_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"fmul_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"fneg_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"fneg_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"fpext_FPIEEE16_FPIEEE32", "(Builtin.FPIEEE16) -> Builtin.FPIEEE32"},
    {"fpext_Vec4xFPIEEE32_Vec4xFPIEEE64", "(Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE64"},
    {"fptosi_FPIEEE16_Int1", "(Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fptosi_FPIEEE64_Int64", "(Builtin.FPIEEE64) -> Builtin.Int64"},
    {"fptosi_Vec2xFPIEEE32_Vec2xInt32", "(Builtin.Vec2xFPIEEE32) -> Builtin.Vec2xInt32"},
    {"fptoui_FPIEEE16_Int1", "(Builtin.FPIEEE16) -> Builtin.Int1"},
    {"fptoui_Vec4xFPIEEE32_Vec4xInt1", "(Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xInt1"},
    {"fptrunc_FPIEEE32_FPIEEE16", "(Builtin.FPIEEE32) -> Builtin.FPIEEE16"},
    {"fptrunc_Vec4xFPIEEE64_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE64) -> Builtin.Vec4xFPIEEE32"},
    {"frem_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"frem_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"fsub_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"fsub_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"gepRaw_Int1", "(Builtin.RawPointer, Builtin.Int1) -> Builtin.RawPointer"},
    {"gepRaw_Word", "(Builtin.RawPointer, Builtin.Word) -> Builtin.RawPointer"},
    {"gep_Int1", "(Builtin.RawPointer, Builtin.Int1, T.Type) -> Builtin.RawPointer"},
    {"gep_Word", "(Builtin.RawPointer, Builtin.Word, T.Type) -> Builtin.RawPointer"},
    {"getCurrentAsyncTask", "() -> Builtin.NativeObject"},
    {"getEnumTag", "(T) -> Builtin.Int32"},
    {"getObjCTypeEncoding", "(T.Type) -> Builtin.RawPointer"},
    {"globalStringTablePointer", "(String) -> Builtin.RawPointer"},
    {"hopToActor", "(T) -> ()"},
    {"initialize", "(__owned T, Builtin.RawPointer) -> ()"},
    {"initializeDefaultActor", "(Builtin.NativeObject) -> ()"},
    {"initializeDistributedRemoteActor", "(T.Type) -> Builtin.RawPointer"},
    {"initializeNonDefaultDistributedActor", "(Builtin.NativeObject) -> ()"},
    {"injectEnumTag", "(inout T, Builtin.Int32) -> ()"},
    {"insertelement_Vec16xFPIEEE16_FPIEEE16_Int32",
     "(Builtin.Vec16xFPIEEE16, Builtin.FPIEEE16, Builtin.Int32) -> Builtin.Vec16xFPIEEE16"},
    {"int_abs_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"int_bitreverse_Int1", "(Builtin.Int1) -> Builtin.Int1"},
    {"int_bswap_Int1", "(Builtin.Int1) -> Builtin.Int1"},
    {"int_ceil_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_copysign_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_cos_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_ctlz_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"int_ctlz_Int64", "(Builtin.Int64, Builtin.Int1) -> Builtin.Int64"},
    {"int_ctpop_Int1", "(Builtin.Int1) -> Builtin.Int1"},
    {"int_cttz_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"int_exp2_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_exp_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_expect_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_expect_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32) -> Builtin.Vec4xFPIEEE32"},
    {"int_fabs_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_floor_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_fma_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_fmuladd_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_is_constant_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.Int1"},
    {"int_is_constant_Vec4xFPIEEE32", "(Builtin.Vec4xFPIEEE32) -> Builtin.Int1"},
    {"int_log10_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_log2_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_log_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_maxnum_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_memcpy_RawPointer_RawPointer_Int64",
     "(Builtin.RawPointer, Builtin.RawPointer, Builtin.Int64, Builtin.Int1) -> ()"},
    {"int_memmove_RawPointer_RawPointer_Int64",
     "(Builtin.RawPointer, Builtin.RawPointer, Builtin.Int64, Builtin.Int1) -> ()"},
    {"int_minnum_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_nearbyint_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_pow_FPIEEE16", "(Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_rint_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_round_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_roundeven_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_sin_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_sqrt_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"int_trap", "() -> Never"},
    {"int_trunc_FPIEEE16", "(Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"inttoptr_Int1", "(Builtin.Int1) -> Builtin.RawPointer"},
    {"inttoptr_Word", "(Builtin.Word) -> Builtin.RawPointer"},
    {"isConcrete", "(T.Type) -> Builtin.Int1"},
    {"isNegative_IntLiteral", "(Builtin.IntLiteral) -> Builtin.Int1"},
    {"isOptional", "(T.Type) -> Builtin.Int1"},
    {"isUnique", "(inout T) -> Builtin.Int1"},
    {"isUnique_native", "(inout T) -> Builtin.Int1"},
    {"is_same_metatype", "(any (~Copyable & ~Escapable).Type, any (~Copyable & ~Escapable).Type) -> Builtin.Int1"},
    {"isbitwisetakable", "(T.Type) -> Builtin.Int1"},
    {"ispod", "(T.Type) -> Builtin.Int1"},
    {"itofp_with_overflow_IntLiteral_FPIEEE16", "(Builtin.IntLiteral) -> Builtin.FPIEEE16"},
    {"load", "(Builtin.RawPointer) -> T"},
    {"loadInvariant", "(Builtin.RawPointer) -> T"},
    {"loadRaw", "(Builtin.RawPointer) -> T"},
    {"lshr_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"lshr_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"makeBorrow", "(__shared T) -> Builtin.Borrow<T>"},
    {"markDependence", "(T, U) -> T"},
    {"mul_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"mul_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"onFastPath", "() -> ()"},
    {"once", "(Builtin.RawPointer, @convention(c) (Builtin.RawPointer) -> ()) -> Builtin.SILToken"},
    {"onceWithContext", "(Builtin.RawPointer, @convention(c) (Builtin.RawPointer) -> (), Builtin.RawPointer) -> ()"},
    {"or_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"or_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"projectTailElems", "(T, U.Type) -> Builtin.RawPointer"},
    {"ptrtoint_Int1", "(Builtin.RawPointer) -> Builtin.Int1"},
    {"ptrtoint_Word", "(Builtin.RawPointer) -> Builtin.Word"},
    {"rebindMemory", "(Builtin.RawPointer, Builtin.Word) -> Builtin.Word"},
    {"reinterpretCast", "(__owned T) -> U"},
    {"release", "(T) -> ()"},
    {"removeTaskLocalValue", "(Builtin.RawPointer) -> ()"},
    {"resumeNonThrowingContinuationReturning", "(Builtin.RawUnsafeContinuation, __owned T) -> ()"},
    {"resumeThrowingContinuationReturning", "(Builtin.RawUnsafeContinuation, __owned T) -> ()"},
    {"resumeThrowingContinuationThrowing", "(Builtin.RawUnsafeContinuation, __owned any Error) -> ()"},
    {"retain", "(T) -> ()"},
    {"s_to_s_checked_trunc_Int128_Int1", "(Builtin.Int128) -> (Builtin.Int1, Builtin.Int1)"},
    {"s_to_s_checked_trunc_Int64_Word", "(Builtin.Int64) -> (Builtin.Word, Builtin.Int1)"},
    {"s_to_s_checked_trunc_IntLiteral_Int64", "(Builtin.IntLiteral) -> (Builtin.Int64, Builtin.Int1)"},
    {"s_to_u_checked_trunc_Int128_Int1", "(Builtin.Int128) -> (Builtin.Int1, Builtin.Int1)"},
    {"sadd_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"sadd_with_overflow_Int64", "(Builtin.Int64, Builtin.Int64, Builtin.Int1) -> (Builtin.Int64, Builtin.Int1)"},
    {"sdiv_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"sdiv_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"sdiv_exact_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"sdiv_exact_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"select_Int1_FPIEEE16", "(Builtin.Int1, Builtin.FPIEEE16, Builtin.FPIEEE16) -> Builtin.FPIEEE16"},
    {"select_Int1_Vec2xInt32", "(Builtin.Int1, Builtin.Vec2xInt32, Builtin.Vec2xInt32) -> Builtin.Vec2xInt32"},
    {"sextOrBitCast_Int128_Int128", "(Builtin.Int128) -> Builtin.Int128"},
    {"sextOrBitCast_Vec2xInt32_Vec2xInt32", "(Builtin.Vec2xInt32) -> Builtin.Vec2xInt32"},
    {"sextOrBitCast_Word_Int64", "(Builtin.Word) -> Builtin.Int64"},
    {"sext_Int16_Int128", "(Builtin.Int16) -> Builtin.Int128"},
    {"sext_Vec16xInt1_Vec16xInt16", "(Builtin.Vec16xInt1) -> Builtin.Vec16xInt16"},
    {"shl_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"shl_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"shufflevector_Vec16xFPIEEE16_Vec16xInt32",
     "(Builtin.Vec16xFPIEEE16, Builtin.Vec16xFPIEEE16, Builtin.Vec16xInt32) -> Builtin.Vec16xFPIEEE16"},
    {"shufflevector_Vec4xFPIEEE32_Vec2xInt32",
     "(Builtin.Vec4xFPIEEE32, Builtin.Vec4xFPIEEE32, Builtin.Vec2xInt32) -> Builtin.Vec2xFPIEEE32"},
    {"sitofp_Int128_FPIEEE16", "(Builtin.Int128) -> Builtin.FPIEEE16"},
    {"sitofp_Vec2xInt32_Vec2xFPIEEE32", "(Builtin.Vec2xInt32) -> Builtin.Vec2xFPIEEE32"},
    {"sizeof", "(T.Type) -> Builtin.Word"},
    {"smul_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"srem_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"srem_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"ssub_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"stackAlloc", "(Builtin.Word, Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"stackDealloc", "(Builtin.RawPointer) -> ()"},
    {"startAsyncLetWithLocalBuffer",
     "(Builtin.RawPointer?, Builtin.RawPointer?, () async throws -> T) -> Builtin.RawPointer"},
    {"staticReport", "(Builtin.Int1, Builtin.Int1, Builtin.RawPointer) -> ()"},
    {"storeRaw", "(__owned T, Builtin.RawPointer) -> ()"},
    {"strideof", "(T.Type) -> Builtin.Word"},
    {"stringObjectOr_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"sub_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"sub_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"sub_Word", "(Builtin.Word, Builtin.Word) -> Builtin.Word"},
    {"take", "(Builtin.RawPointer) -> T"},
    {"takeArrayBackToFront", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"takeArrayFrontToBack", "(T.Type, Builtin.RawPointer, Builtin.RawPointer, Builtin.Word) -> ()"},
    {"targetOSVersionAtLeast", "(Builtin.Int32, Builtin.Int32, Builtin.Int32) -> Builtin.Int32"},
    {"targetOSVersionOrVariantOSVersionAtLeast",
     "(Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32, Builtin.Int32) -> Builtin.Int32"},
    {"targetVariantOSVersionAtLeast", "(Builtin.Int32, Builtin.Int32, Builtin.Int32) -> Builtin.Int32"},
    {"taskAddCancellationHandler", "(() -> ()) -> UnsafeRawPointer"},
    {"taskAddPriorityEscalationHandler", "((UInt8, UInt8) -> ()) -> UnsafeRawPointer"},
    {"taskCancellationShieldPop", "() -> ()"},
    {"taskCancellationShieldPush", "() -> Builtin.Int1"},
    {"taskRemoveCancellationHandler", "(UnsafeRawPointer) -> ()"},
    {"taskRemovePriorityEscalationHandler", "(UnsafeRawPointer) -> ()"},
    {"taskRunInline", "(() async -> T) -> T"},
    {"truncOrBitCast_Int128_Int1", "(Builtin.Int128) -> Builtin.Int1"},
    {"truncOrBitCast_Int64_Word", "(Builtin.Int64) -> Builtin.Word"},
    {"truncOrBitCast_Vec2xInt32_Vec2xInt32", "(Builtin.Vec2xInt32) -> Builtin.Vec2xInt32"},
    {"trunc_Int128_Int1", "(Builtin.Int128) -> Builtin.Int1"},
    {"trunc_Int64_Int32", "(Builtin.Int64) -> Builtin.Int32"},
    {"trunc_Vec2xInt64_Vec2xInt32", "(Builtin.Vec2xInt64) -> Builtin.Vec2xInt32"},
    {"trunc_Word_Int8", "(Builtin.Word) -> Builtin.Int8"},
    {"tsanInoutAccess", "(T) -> ()"},
    {"typePtrAuthDiscriminator", "(T.Type) -> Builtin.Int64"},
    {"u_to_s_checked_trunc_Int128_Int1", "(Builtin.Int128) -> (Builtin.Int1, Builtin.Int1)"},
    {"u_to_u_checked_trunc_Int128_Int1", "(Builtin.Int128) -> (Builtin.Int1, Builtin.Int1)"},
    {"uadd_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"udiv_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"udiv_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"udiv_exact_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"udiv_exact_Vec4xInt1", "(Builtin.Vec4xInt1, Builtin.Vec4xInt1) -> Builtin.Vec4xInt1"},
    {"uitofp_Int128_FPIEEE16", "(Builtin.Int128) -> Builtin.FPIEEE16"},
    {"uitofp_Vec4xInt1_Vec4xFPIEEE32", "(Builtin.Vec4xInt1) -> Builtin.Vec4xFPIEEE32"},
    {"umul_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"unexpectedError", "(any Error) -> Never"},
    {"unprotectedAddressOf", "(inout T) -> Builtin.RawPointer"},
    {"unprotectedAddressOfBorrow", "(T) -> Builtin.RawPointer"},
    {"unprotectedStackAlloc", "(Builtin.Word, Builtin.Word, Builtin.Word) -> Builtin.RawPointer"},
    {"unreachable", "() -> Never"},
    {"unsafeCastToNativeObject", "(__owned T) -> Builtin.NativeObject"},
    {"urem_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"usub_with_overflow_Int1", "(Builtin.Int1, Builtin.Int1, Builtin.Int1) -> (Builtin.Int1, Builtin.Int1)"},
    {"valueToBridgeObject", "(T) -> Builtin.BridgeObject"},
    {"willThrow", "(any Error) -> ()"},
    {"withUnsafeContinuation", "((Builtin.RawUnsafeContinuation) -> ()) async -> sending T"},
    {"withUnsafeThrowingContinuation", "((Builtin.RawUnsafeContinuation) -> ()) async throws -> sending T"},
    {"wordAtIndex_IntLiteral", "(Builtin.IntLiteral, Builtin.Word) -> Builtin.Word"},
    {"xor_Int1", "(Builtin.Int1, Builtin.Int1) -> Builtin.Int1"},
    {"xor_Vec16xInt16", "(Builtin.Vec16xInt16, Builtin.Vec16xInt16) -> Builtin.Vec16xInt16"},
    {"zeroInitializer", "() -> T"},
    {"zextOrBitCast_Int128_Int128", "(Builtin.Int128) -> Builtin.Int128"},
    {"zextOrBitCast_Int8_Int64", "(Builtin.Int8) -> Builtin.Int64"},
    {"zextOrBitCast_Vec2xInt32_Vec2xInt32", "(Builtin.Vec2xInt32) -> Builtin.Vec2xInt32"},
    {"zext_Int16_Int128", "(Builtin.Int16) -> Builtin.Int128"},
    {"zext_Vec2xInt32_Vec2xInt64", "(Builtin.Vec2xInt32) -> Builtin.Vec2xInt64"},
};

/* The stock compiler has none of these. */
static const char *const refused[] = {
    "Foo",
    "add",
    "add_",
    "add_Foo",
    "add_FPIEEE64",
    "add_RawPointer",
    "add_IntLiteral",
    "add_NativeObject",
    "add_Int0",
    "add_Vec0xInt8",
    "add_Vec1025xInt8",
    "add_Vec4xFoo",
    "add_Vec4xFPIEEE32",
    "add_Int64x",
    "add_int64",
    "fadd_Int64",
    "cmp_foo_Int64",
    "cmp_eq_FPIEEE64",
    "cmp_slt_RawPointer",
    "cmp_eq_NativeObject",
    "fcmp_true_FPIEEE64",
    "fcmp_false_FPIEEE64",
    "sadd_with_overflow_Vec4xInt32",
    "sdiv_with_overflow_Int64",
    "urem_Vec4xInt32",
    "trunc_Int8_Int64",
    "trunc_Int64_Int64",
    "trunc_Int64_Word",
    "trunc_Word_Int64",
    "trunc_Vec4xInt32_Int8",
    "sext_Int64_Int8",
    "sext_Word_Int64",
    "sextOrBitCast_Int64_Word",
    "truncOrBitCast_Word_Int64",
    "s_to_s_checked_trunc_Int8_Int64",
    "s_to_s_checked_trunc_Vec4xInt32_Vec4xInt8",
    "u_to_u_checked_trunc_IntLiteral_Int64",
    "s_to_s_checked_conversion_Int64_Int64",
    "fpext_FPIEEE64_FPIEEE16",
    "fptrunc_FPIEEE16_FPIEEE64",
    "itofp_with_overflow_Int64_FPIEEE64",
    "bitWidth_Int64",
    "wordAtIndex_Int64",
    "extractelement_Vec4xInt32_Int64",
    "extractelement_Int64_Int64",
    "insertelement_Vec4xInt32_Int8_Int32",
    "insertelement_Vec4xInt32_Int32_Int64",
    "shufflevector_Vec4xInt32_Int32",
    "stringObjectOr_RawPointer",
    "atomicload_release_Int64",
    "atomicload_acqrel_Int64",
    "atomicload_foo_Int64",
    "atomicload_seqcst_singlethread_volatile_Int64",
    "atomicload_seqcst_weak_Int64",
    "atomicstore_acquire_Int64",
    "atomicrmw_foo_seqcst_Int64",
    "atomicrmw_add_seqcst_FPIEEE64",
    "atomicrmw_add_Int64",
    "cmpxchg_seqcst_Int64",
    "cmpxchg_seqcst_release_Int64",
    "cmpxchg_monotonic_acquire_Int64",
    "cmpxchg_seqcst_seqcst_volatile_weak_Int64",
    "fence",
    "fence_monotonic",
    "fence_foo",
    "int_foo_Int64",
    "allocWithTailElems",
    "allocWithTailElems_0",
    "endCOWMutation_native",
    "isUnique_foo",
    "beginCOWMutation_foo",
    "loadBorrow",
    "canBeObjCClass",
    "unsafeGuaranteed",
    "startAsyncLet",
    "stringObjectOr",
};

static unsigned checks, failures;

static bool check(bool ok, const char *what) {
    ++checks;
    if (ok) return true;
    ++failures;
    fprintf(stderr, "FAIL %s\n", what);
    return false;
}

typedef struct Text {
    char buf[1024];
    size_t len;
} Text;

static void put(Text *t, StrView s) {
    for (uint32_t i = 0; i < s.len && t->len + 1u < sizeof(t->buf); ++i) t->buf[t->len++] = s.ptr[i];
    t->buf[t->len] = '\0';
}

static void puts_to(Text *t, const char *s) { put(t, sv_from_cstr(s)); }

static bool is_protocol(const TcContext *ctx, const TcType *ty) {
    return ty->kind == TC_TY_NOMINAL && ty->as.nominal.type_def_idx < ctx->typedef_count &&
           ctx->typedefs[ty->as.nominal.type_def_idx].kind == TC_NOM_PROTOCOL;
}

static void put_type(Text *t, TcContext *ctx, TcType *ty);

static void put_function(Text *t, TcContext *ctx, const TcType *fn) {
    puts_to(t, "(");
    for (uint32_t i = 0; i < fn->as.func.param_count; ++i) {
        const TcFuncParam *p = &fn->as.func.params[i];
        if (i) puts_to(t, ", ");
        if (p->facts.sending) puts_to(t, "sending ");
        if (p->facts.escaping) puts_to(t, "@escaping ");
        if (p->is_inout) puts_to(t, "inout ");
        if (p->facts.own == TC_OWN_CONSUMING) puts_to(t, "consuming ");
        if (p->facts.own == TC_OWN_BORROWING) puts_to(t, "borrowing ");
        put_type(t, ctx, p->type);
    }
    puts_to(t, ")");
    if (fn->as.func.is_async) puts_to(t, " async");
    if (fn->as.func.is_throws) puts_to(t, " throws");
    if (fn->as.func.thrown) {
        puts_to(t, "(");
        put_type(t, ctx, fn->as.func.thrown);
        puts_to(t, ")");
    }
    puts_to(t, " -> ");
    if (fn->as.func.sending_result) puts_to(t, "sending ");
    put_type(t, ctx, fn->as.func.ret);
}

static void put_type(Text *t, TcContext *ctx, TcType *ty) {
    StrView name;
    if (tc_is_builtin_type(ctx, ty, &name)) {
        puts_to(t, "Builtin.");
        put(t, name);
        for (uint32_t i = 0; i < ty->as.nominal.type_arg_count; ++i) {
            puts_to(t, i ? ", " : "<");
            put_type(t, ctx, ty->as.nominal.type_args[i]);
        }
        if (ty->as.nominal.type_arg_count) puts_to(t, ">");
    } else if (ty->kind == TC_TY_PRIM && ty->as.prim == TC_PRIM_VOID) {
        puts_to(t, "()");
    } else if (ty->kind == TC_TY_OPTIONAL) {
        bool parens = is_protocol(ctx, ty->as.inner);
        if (parens) puts_to(t, "(");
        put_type(t, ctx, ty->as.inner);
        puts_to(t, parens ? ")?" : "?");
    } else if (ty->kind == TC_TY_METATYPE) {
        put_type(t, ctx, ty->as.inner);
        puts_to(t, ".Type");
    } else if (ty->kind == TC_TY_TUPLE) {
        for (uint32_t i = 0; i < ty->as.tuple.count; ++i) {
            puts_to(t, i ? ", " : "(");
            if (ty->as.tuple.elems[i].label.len) {
                put(t, ty->as.tuple.elems[i].label);
                puts_to(t, ": ");
            }
            put_type(t, ctx, ty->as.tuple.elems[i].type);
        }
        puts_to(t, ")");
    } else if (ty->kind == TC_TY_FUNC) {
        put_function(t, ctx, ty);
    } else if (ty->kind == TC_TY_ANY && ty->exist & TC_EXIST_SUPPRESSED) {
        puts_to(t, "any (~Copyable & ~Escapable)");
    } else {
        char buf[128];
        tc_format_type(ctx, ty, buf, sizeof(buf));
        if (is_protocol(ctx, ty)) puts_to(t, "any ");
        puts_to(t, buf);
    }
}

/* The older words for the same ownership, and a convention that the checker does not keep. */
static void put_expected(Text *t, const char *s) {
    static const char *const words[][2] = {
        {"__owned ", "consuming "}, {"__shared ", "borrowing "}, {"@convention(c) ", ""}};
    while (*s) {
        size_t i = 0;
        while (i < 3 && strncmp(s, words[i][0], strlen(words[i][0]))) ++i;
        if (i < 3) {
            puts_to(t, words[i][1]);
            s += strlen(words[i][0]);
        } else {
            put(t, sv_make(s++, 1));
        }
    }
}

static bool symbol_agrees(TcSymbol *sym) {
    const TcType *fn = sym->type;
    bool ok = sym->kind == TC_SYM_FUNC && sym->origin == TC_ORIGIN_BUILTIN && !sym->is_from_sdk && !sym->not_known &&
              fn->as.func.param_count == sym->param_count && fn->as.func.ret == sym->ret_type &&
              fn->as.func.is_throws == sym->is_throws && fn->as.func.is_async == sym->is_async;
    for (uint32_t i = 0; ok && i < sym->param_count; ++i)
        ok = sym->params[i].type == fn->as.func.params[i].type && sym->params[i].is_inout == fn->as.func.params[i].is_inout;
    for (uint32_t i = 0; ok && i < sym->gen_param_count; ++i)
        ok = sym->gen_params[i].name.len == 1 && sym->gen_params[i].name.ptr[0] == "TUVW"[i];
    return ok;
}

/* 1: the same type. 0: no function. -1: something else, which is reported. */
static int compare(TcContext *ctx, StrView name, const char *type) {
    TcSymbol *sym = tc_builtin_symbol(ctx, name);
    if (!sym) return 0;
    Text got = {0}, want = {0};
    put_expected(&want, type);
    put_function(&got, ctx, sym->type);
    if (!strcmp(got.buf, want.buf) && symbol_agrees(sym) && sv_eq(sym->name, name) && tc_builtin_symbol(ctx, name) == sym)
        return 1;
    fprintf(stderr, "%.*s\n  want %s\n  got  %s\n", (int)name.len, name.ptr, want.buf, got.buf);
    return -1;
}

static void check_file(TcContext *ctx, const char *path) {
    FILE *f = fopen(path, "r");
    if (!check(f != NULL, path)) return;
    char line[2048];
    unsigned same = 0, missing = 0;
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\n")] = '\0';
        char *type = strchr(line, '\t');
        if (!type) continue;
        *type++ = '\0';
        if (!strcmp(type, "NONE")) {
            check(!tc_builtin_symbol(ctx, sv_from_cstr(line)), line);
            continue;
        }
        int answer = compare(ctx, sv_from_cstr(line), type);
        check(answer >= 0, line);
        same += answer == 1;
        missing += answer == 0;
        if (!answer) printf("missing %s\n", line);
    }
    fclose(f);
    printf("%s: %u with the same type, %u not known here\n", path, same, missing);
}

static void check_types(TcContext *ctx) {
    static const char *const types[] = {
        "Int1", "Int7", "Int64", "Int2048", "Word", "IntLiteral", "RawPointer", "NativeObject", "BridgeObject",
        "UnsafeValueBuffer", "FPIEEE16", "FPIEEE32", "FPIEEE64", "FPIEEE80", "Vec4xInt32", "Vec1024xInt8", "Vec4xFPIEEE32",
        "Executor", "Job", "SILToken", "RawUnsafeContinuation", "DefaultActorStorage",
    };
    static const char *const others[] = {"", "Int0", "Int65535", "Foo", "FPIEEE33", "Vec0xInt8", "Vec1025xInt8",
                                         "Vec4xFoo", "UnknownObject", "Borrow"};
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i) {
        TcType *ty = tc_builtin_named(ctx, sv_from_cstr(types[i]));
        StrView name = sv_empty();
        check(ty && tc_is_builtin_type(ctx, ty, &name) && sv_eq_cstr(name, types[i]), types[i]);
        check(ty == tc_builtin_named(ctx, sv_from_cstr(types[i])), "one object for equal types");
    }
    for (size_t i = 0; i < sizeof(others) / sizeof(*others); ++i)
        check(!tc_builtin_named(ctx, sv_from_cstr(others[i])), others[i]);
    TcType *args[2] = {tc_mk_int(ctx), tc_mk_string(ctx)};
    TcType *borrow = tc_builtin_generic(ctx, sv_from_cstr("Borrow"), args, 1);
    check(borrow && borrow->as.nominal.type_arg_count == 1 && tc_is_builtin_type(ctx, borrow, NULL), "Borrow");
    check(tc_builtin_generic(ctx, sv_from_cstr("FixedArray"), args, 2) != NULL, "FixedArray");
    check(!tc_builtin_generic(ctx, sv_from_cstr("FixedArray"), args, 1), "FixedArray with one argument");
    check(!tc_builtin_generic(ctx, sv_from_cstr("Int64"), args, 1), "Int64 with an argument");
    check(!tc_is_builtin_type(ctx, tc_mk_int(ctx), NULL) && !tc_is_builtin_type(ctx, NULL, NULL), "Int is not from Builtin");
}

/* Labels and default values are not part of the types above. */
static void check_labels(TcContext *ctx) {
    static const char *const labels[] = {"flags", "initialSerialExecutor", "taskGroup", "initialTaskExecutor",
                                         "initialTaskExecutorConsuming", "taskName", "operation"};
    static const char *const names[] = {"createTask", "createDiscardingTask"};
    for (size_t f = 0; f < 2; ++f) {
        TcSymbol *sym = tc_builtin_symbol(ctx, sv_from_cstr(names[f]));
        if (!check(sym && sym->param_count == 7, names[f])) continue;
        for (uint32_t i = 0; i < 7; ++i)
            check(sv_eq_cstr(sym->params[i].label, labels[i]) && sym->params[i].has_default == (i > 0 && i < 6), labels[i]);
    }
    TcSymbol *add = tc_builtin_symbol(ctx, sv_from_cstr("taskAddCancellationHandler"));
    TcSymbol *remove = tc_builtin_symbol(ctx, sv_from_cstr("taskRemoveCancellationHandler"));
    TcSymbol *plain = tc_builtin_symbol(ctx, sv_from_cstr("add_Int64"));
    check(add && sv_eq_cstr(add->params[0].label, "handler") && add->params[0].facts.noescape, "handler");
    check(remove && sv_eq_cstr(remove->params[0].label, "record"), "record");
    check(plain && !plain->params[0].label.len && !plain->params[1].label.len, "no labels");
}

static TcContext *open_context(void) {
    TcOptions options = {0};
    TcContext *ctx = tc_create(&options);
    static const struct { const char *module, *name; TcNomKind kind; } library[] = {
        {"Swift", "UnsafeRawPointer", TC_NOM_STRUCT}, {"Swift", "Error", TC_NOM_PROTOCOL},
        {"_Concurrency", "Actor", TC_NOM_PROTOCOL}, {"_Concurrency", "TaskExecutor", TC_NOM_PROTOCOL}};
    for (size_t i = 0; i < sizeof(library) / sizeof(*library); ++i) {
        StrView module = sv_from_cstr(library[i].module), name = sv_from_cstr(library[i].name);
        if (tc_find_typedef_idx_in_mod(ctx, module, name) == TC_NO_INDEX) tc_add_typedef(ctx, module, name, library[i].kind);
    }
    return ctx;
}

int main(int argc, char **argv) {
    TcContext *ctx = open_context();
    for (size_t i = 0; i < sizeof(known) / sizeof(*known); ++i)
        check(compare(ctx, sv_from_cstr(known[i].name), known[i].type) == 1, known[i].name);
    for (size_t i = 0; i < sizeof(refused) / sizeof(*refused); ++i)
        check(!tc_builtin_symbol(ctx, sv_from_cstr(refused[i])), refused[i]);
    check(!tc_builtin_symbol(ctx, sv_empty()), "the empty name");
    /* A name is part of a file and has no zero at its end. */
    check(!tc_builtin_symbol(ctx, sv_make("addressof", 7)) && tc_builtin_symbol(ctx, sv_make("retain_", 6)),
          "the length counts");
    check_types(ctx);
    check_labels(ctx);
    int32_t cost = 0;
    TcSymbol *same = tc_builtin_symbol(ctx, sv_from_cstr("is_same_metatype"));
    check(same && tc_assignable(ctx, tc_mk_meta(ctx, tc_mk_int(ctx)), same->params[0].type, &cost), "any metatype fits");

    TcContext *other = open_context();
    StrView name = sv_from_cstr("reinterpretCast");
    check(tc_builtin_symbol(other, name) != tc_builtin_symbol(ctx, name), "each context has its own symbols");
    tc_destroy(other);
    if (argc > 1) check_file(ctx, argv[1]);
    tc_destroy(ctx);
    printf("builtin functions: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

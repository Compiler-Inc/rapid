#!/bin/bash
# builtins.sh <out folder>: how raw SIL of the concurrency library calls each function of the Builtin module that the group
# "Tasks" of one/builtins.def names. One line for each different shape: the line of the call, with the operands as their
# ownership (owned, guaranteed, none, address), found at the instruction or parameter that makes them. A build machine runs it.
out=$1; mkdir -p "$out"
SDK=$(xcrun --sdk iphonesimulator --show-sdk-path)
I=$SDK/usr/lib/swift/_Concurrency.swiftmodule/arm64-apple-ios-simulator.swiftinterface
flags="$(sed -n 's,^// swift-module-flags: ,,p' "$I") $(sed -n 's,^// swift-module-flags-ignorable: ,,p' "$I" | sed 's/-interface-compiler-version [0-9.]*//')"
xcrun swift-frontend -emit-silgen $flags -disable-objc-attr-requires-foundation-module -sdk "$SDK" "$I" -o "$out/c.raw" 2> "$out/c.err" || grep -m3 error: "$out/c.err"
grep -vE '^ *(debug_value|//)' "$out/c.raw" | sed -E 's, *// .*$,,' > "$out/c.sil"
names='withUnsafeContinuation|withUnsafeThrowingContinuation|extractFunctionIsolation|createTask|createDiscardingTask|resumeNonThrowingContinuationReturning|resumeThrowingContinuationReturning|resumeThrowingContinuationThrowing|createTaskGroup|createTaskGroupWithFlags|destroyTaskGroup|addTaskLocalValue|removeTaskLocalValue|taskAddCancellationHandler|taskRemoveCancellationHandler|taskAddPriorityEscalationHandler|taskRemovePriorityEscalationHandler|taskCancellationShieldPush|taskCancellationShieldPop|buildMainActorExecutorRef|buildDefaultActorExecutorRef|buildOrdinarySerialExecutorRef|buildComplexEqualitySerialExecutorRef|buildOrdinaryTaskExecutorRef|distributedActorAsAnyActor'
grep -nE "builtin \"($names)\"" "$out/c.sil" | sed -E 's/%[0-9]+/%/g; s/^[0-9]+: *//' | sort | uniq -c | sort -rn

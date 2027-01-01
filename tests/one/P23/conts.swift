// flags: -parse-stdlib
// Continuations with every kind of result, and what is wanted of them.
import Swift
import _Concurrency
nonisolated final class Box: Sendable { init() {} }
nonisolated func pair(_ a: Box, _ b: Box) -> Box { a }
@concurrent nonisolated func nothing(_ body: (Builtin.RawUnsafeContinuation) -> ()) async { return await Builtin.withUnsafeContinuation(body) }
@concurrent nonisolated func box(_ body: (Builtin.RawUnsafeContinuation) -> ()) async -> Box { return await Builtin.withUnsafeContinuation(body) }
@concurrent nonisolated func generic<T>(_ body: (Builtin.RawUnsafeContinuation) -> ()) async -> sending T { return await Builtin.withUnsafeContinuation(body) }
@concurrent nonisolated func genericFails<T>(_ body: (Builtin.RawUnsafeContinuation) -> ()) async throws -> sending T { return try await Builtin.withUnsafeThrowingContinuation(body) }
@concurrent nonisolated func function(_ body: (Builtin.RawUnsafeContinuation) -> ()) async -> (Int) -> Int { return await Builtin.withUnsafeContinuation(body) }
@MainActor func onMain(_ body: (Builtin.RawUnsafeContinuation) -> ()) async throws -> Box { return try await Builtin.withUnsafeThrowingContinuation(body) }
func param(_ a: isolated (any Actor)?, _ body: (Builtin.RawUnsafeContinuation) -> ()) async -> Box { return await Builtin.withUnsafeContinuation(body) }
@concurrent nonisolated func handled(_ b: Box, _ body: (Builtin.RawUnsafeContinuation) -> ()) async -> Box { do { return try await Builtin.withUnsafeThrowingContinuation(body) } catch { return b } }
@concurrent nonisolated func held(_ body: (Builtin.RawUnsafeContinuation) -> ()) async throws -> Box { return pair(Box(), try await Builtin.withUnsafeThrowingContinuation(body)) }

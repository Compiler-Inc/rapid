// Public entry points keep both sides of each boundary visible at -O.
@frozen public struct Tiny: Error {
    public let code: UInt16
}
@frozen public struct Wide: Error {
    public let a, b, c, d, e: UInt64
}

@inline(never) @_silgen_name("probe_untyped")
public func untyped(_ value: UInt64) throws -> UInt64 {
    if value == 0 { throw Tiny(code: 1) }
    return value
}
@inline(never) @_silgen_name("probe_tiny")
public func tiny(_ value: UInt64) throws(Tiny) -> UInt64 {
    if value == 0 { throw Tiny(code: 2) }
    return value
}
@inline(never) @_silgen_name("probe_wide")
public func wide(_ value: UInt64) throws(Wide) -> UInt64 {
    if value == 0 { throw Wide(a: 3, b: 4, c: 5, d: 6, e: 7) }
    return value
}
@inline(never) @_silgen_name("probe_generic")
public func generic<E: Error>(_ value: UInt64, _ failure: E) throws(E) -> UInt64 {
    if value == 0 { throw failure }
    return value
}

@inline(never) @_silgen_name("probe_async")
public func asyncCall(_ value: UInt64) async throws -> UInt64 {
    try untyped(value)
}
@inline(never) @_silgen_name("probe_async_tiny")
public func asyncTiny(_ value: UInt64) async throws(Tiny) -> UInt64 {
    try tiny(value)
}
@inline(never) @_silgen_name("probe_async_wide")
public func asyncWide(_ value: UInt64) async throws(Wide) -> UInt64 {
    try wide(value)
}
@inline(never) @_silgen_name("probe_async_generic")
public func asyncGeneric<E: Error>(_ value: UInt64, _ failure: E) async throws(E) -> UInt64 {
    try generic(value, failure)
}
@_silgen_name("probe_catch")
public func catchErrors<E: Error>(_ value: UInt64, _ failure: E) async -> UInt64 {
    do {
        let a = try await asyncCall(value)
        let b = try await asyncTiny(a)
        let c = try await asyncWide(b)
        return try await asyncGeneric(c, failure)
    } catch {
        return 0
    }
}

@frozen public struct Cell {
    public var word: UInt64
    public var view: UInt64 {
        @inline(never) _read { yield word }
        @inline(never) _modify { yield &word }
    }
}
@_silgen_name("probe_modify")
public func modify(_ x: inout Cell, _ body: (inout UInt64) throws -> Void) throws {
    try body(&x.view)
}

public final class Stamp: Sendable {
    public let value: UInt64
    public init(_ value: UInt64) { self.value = value }
}
@_silgen_name("probe_capture")
public func capture(_ tag: Stamp, _ n: UInt64) -> () -> UInt64 {
    { tag.value &+ n }
}
@_silgen_name("probe_async_capture")
public func asyncCapture(_ tag: Stamp, _ n: UInt64) -> () async -> UInt64 {
    { tag.value &+ n }
}
@_silgen_name("probe_generic_capture")
public func genericCapture<T>(_ item: T) -> () -> T {
    { item }
}
@_silgen_name("probe_caller")
public nonisolated(nonsending) func caller(_ n: UInt64) async -> UInt64 { n }
@_silgen_name("probe_erased")
public func erased(_ tag: Stamp, actor: isolated any Actor) -> @isolated(any) () -> UInt64 {
    { _ = actor; return tag.value }
}

// Separate the error payload size from the normal result shape.
@frozen public struct Pair: Error { public let a, b: UInt64 }
@frozen public struct Triple: Error { public let a, b, c: UInt64 }
@frozen public struct Quad: Error { public let a, b, c, d: UInt64 }
@frozen public struct Real: Error { public let value: Double }

@_silgen_name("probe_pair")
public func pair(_ fail: Bool) throws(Pair) {
    if fail { throw Pair(a: 1, b: 2) }
}
@_silgen_name("probe_triple")
public func triple(_ fail: Bool) throws(Triple) {
    if fail { throw Triple(a: 1, b: 2, c: 3) }
}
@_silgen_name("probe_quad")
public func quad(_ fail: Bool) throws(Quad) {
    if fail { throw Quad(a: 1, b: 2, c: 3, d: 4) }
}
@_silgen_name("probe_real")
public func real(_ n: UInt64) throws(Real) -> UInt64 {
    if n == 0 { throw Real(value: 1.25) }
    return n
}
@_silgen_name("probe_tiny_fp")
public func tinyFP(_ n: Double) throws(Tiny) -> Double {
    if n == 0 { throw Tiny(code: 2) }
    return n
}
@_silgen_name("probe_real_fp")
public func realFP(_ n: Double) throws(Real) -> Double {
    if n == 0 { throw Real(value: 1.25) }
    return n
}
@_silgen_name("probe_quad_fp")
public func quadFP(_ n: Double) throws(Quad) -> Double {
    if n == 0 { throw Quad(a: 1, b: 2, c: 3, d: 4) }
    return n
}

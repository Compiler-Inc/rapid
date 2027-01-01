@frozen public struct Tiny: Error { public let code: UInt16 }
@frozen public struct Floating: Error { public let code: Double }
@frozen public struct Wide: Error { public let a, b, c, d, e: UInt64 }

@_silgen_name("host_tiny")
public func tiny(_ n: UInt64) throws(Tiny) -> UInt64 {
    if n == 0 { throw Tiny(code: 0xba98) }
    return n
}

@_silgen_name("host_catch")
public func caught(_ n: UInt64) throws(Tiny) -> UInt64 { try tiny(n) }

@_silgen_name("host_wide")
public func wide(_ n: UInt64) throws(Wide) -> UInt64 {
    if n == 0 { throw Wide(a: 8, b: 13, c: 21, d: 34, e: .max) }
    return n
}

@_silgen_name("host_fp")
public func floating(_ n: UInt64) throws(Floating) -> UInt64 {
    if n == 0 { throw Floating(code: -76.125) }
    return n
}

@_silgen_name("host_untyped")
public func untyped(_ n: UInt64) throws -> UInt64 {
    if n == 0 { throw Tiny(code: 4521) }
    return n
}

@_silgen_name("relay_tiny") func relayTiny(_ n: UInt64) throws(Tiny) -> UInt64
@_silgen_name("relay_wide") func relayWide(_ n: UInt64) throws(Wide) -> UInt64
@_silgen_name("relay_fp") func relayFP(_ n: UInt64) throws(Floating) -> UInt64
@_silgen_name("relay_untyped") func relayUntyped(_ n: UInt64) throws -> UInt64
@_silgen_name("catch_tiny") func catchTiny(_ n: UInt64) -> UInt64

@main enum Errors {
    static func main() {
        for n in [UInt64(1), .max, 42] {
            precondition((try? relayTiny(n)) == n)
            precondition((try? relayWide(n)) == n)
            precondition((try? relayFP(n)) == n)
            precondition((try? relayUntyped(n)) == n)
            precondition(catchTiny(n) == n)
        }
        for _ in 0..<100 {
            do { _ = try relayTiny(0); preconditionFailure() }
            catch { precondition(error.code == 0xba98) }
            do { _ = try relayWide(0); preconditionFailure() }
            catch { precondition((error.a, error.b, error.c, error.d, error.e) == (8, 13, 21, 34, .max)) }
            do { _ = try relayFP(0); preconditionFailure() }
            catch { precondition(error.code == -76.125) }
            do { _ = try relayUntyped(0); preconditionFailure() }
            catch { precondition((error as? Tiny)?.code == 4521) }
            precondition(catchTiny(0) == 7331)
        }
        print("Typed and untyped normal and error transfers passed")
    }
}

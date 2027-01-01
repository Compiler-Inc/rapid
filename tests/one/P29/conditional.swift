public protocol Left {
    func left(_ seed: UInt64) -> UInt64
}

public protocol Right {
    func right(_ seed: UInt64) -> UInt64
}

public struct Pair<A, B> {
    let first: A
    let second: B
}

protocol Provider {
    func digest(_ seed: UInt64) -> UInt64
}

extension Pair: Provider where A: Left, B: Right {
    func digest(_ seed: UInt64) -> UInt64 { host(self, seed) }
}

// These extension methods receive the actual Self metadata and conditional
// witness table after the explicit words. Their bodies are native entries.
extension Provider {
    @_silgen_name("conditional_registers")
    func registers(_ seed: UInt64) -> UInt64

    @_silgen_name("conditional_stack")
    func stack(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64,
               _ e: UInt64, _ f: UInt64, _ seed: UInt64) -> UInt64
}

@inline(never)
@_silgen_name("conditional_host")
public func host<A: Left, B: Right>(_ pair: Pair<A, B>, _ seed: UInt64) -> UInt64 {
    let size = UInt64(MemoryLayout<A>.size) << 32 | UInt64(MemoryLayout<B>.stride)
    return pair.second.right(pair.first.left(seed)) ^ size
}

private struct Tiny: Left, Right {
    let n: UInt16
    func left(_ seed: UInt64) -> UInt64 { seed &* 17 &+ UInt64(n) }
    func right(_ seed: UInt64) -> UInt64 { (seed ^ UInt64(n)) &* 31 }
}

private final class Marker {
    let n: UInt64
    init(_ n: UInt64) { self.n = n }
}

private struct Wide: Left, Right {
    let a, b, c: UInt64
    let marker: Marker
    func left(_ seed: UInt64) -> UInt64 { (seed &+ a &+ marker.n) ^ b }
    func right(_ seed: UInt64) -> UInt64 { (seed &* c ^ marker.n) &- a }
}

@main
enum ConditionalProbe {
    @inline(never)
    private static func check<P: Provider>(_ pair: P) {
        let seeds: [UInt64] = [0, 1, 1 << 63, .max, 0x91ac_651a_bd42_305f]
        for seed in seeds {
            let expected = pair.digest(seed)
            precondition(pair.registers(seed) == expected)
            precondition(pair.stack(11, 22, 33, 44, 55, 66, seed) == expected)
        }
    }

    @inline(never)
    private static func exercise(_ marker: Marker) {
        let tiny = Tiny(n: 73)
        let wide = Wide(a: 11, b: 97, c: 53, marker: marker)
        check(Pair(first: tiny, second: wide))
        check(Pair(first: wide, second: tiny))
    }

    static func main() {
        weak var observed: Marker?
        do {
            let marker = Marker(179)
            observed = marker
            exercise(marker)
        }
        precondition(observed == nil)
        print("P29 conditional witnesses in registers and on the stack passed")
    }
}

public protocol ContextSample {
    func measure(_ seed: UInt64) -> UInt64
}

@_silgen_name("context_host")
@inline(never)
public func contextHost<T: ContextSample>(_ value: T, _ seed: UInt64) -> UInt64 {
    let layout = UInt64(MemoryLayout<T>.size) << 32 | UInt64(MemoryLayout<T>.stride)
    return value.measure(seed) ^ layout
}

@_silgen_name("context_offsets")
func contextOffsets() -> (Int, Int)

@_silgen_name("context_plain")
func contextPlain<T: ContextSample>(_ value: T, _ seed: UInt64, _ context: inout Int8) -> UInt64

@_silgen_name("context_isolated")
func contextIsolated<T: ContextSample>(_ value: T, _ seed: UInt64, _ context: inout Int8) -> UInt64

private struct Tiny: ContextSample {
    let byte: UInt8
    func measure(_ seed: UInt64) -> UInt64 { seed &+ UInt64(byte) }
}

private final class Reference: ContextSample {
    let factor: UInt64
    init(_ factor: UInt64) { self.factor = factor }
    func measure(_ seed: UInt64) -> UInt64 { seed &* factor }
}

private struct Wide: ContextSample {
    let lanes: SIMD2<UInt64>
    let reference: Reference
    let text: String
    func measure(_ seed: UInt64) -> UInt64 {
        reference.measure(seed ^ lanes[0]) &+ lanes[1] &+ UInt64(text.utf8.count)
    }
}

private struct Wrapped<Base: ContextSample>: ContextSample {
    let base: Base
    func measure(_ seed: UInt64) -> UInt64 { base.measure(~seed) }
}

// Keep the existential in a stored property. Passing it directly to a
// generic byte reader can open it and expose only its concrete payload.
private struct Storage {
    var value: any ContextSample
}

@inline(never)
private func check<T: ContextSample>(_ value: T) {
    let (plain, isolated) = contextOffsets()
    precondition(plain == 16 && isolated == 32)
    var erased = Storage(value: value)
    withUnsafeBytes(of: &erased) { existential in
        precondition(existential.count == 40)
        // Only borrow the two trailing words. The existential owns its
        // payload for the entire synchronous call, including boxed values.
        let keys = existential.baseAddress!.advanced(by: 24)
        for offset in [plain, isolated] {
            withUnsafeTemporaryAllocation(byteCount: offset + 16, alignment: 16) { storage in
                let base = storage.baseAddress!
                let header = base.initializeMemory(as: Int8.self, repeating: 0, count: offset)
                base.advanced(by: offset).copyMemory(from: keys, byteCount: 16)
                let seeds: [UInt64] = [0, 1, 37, 1 << 63, .max - 1, .max]
                for seed in seeds {
                    let expected = contextHost(value, seed)
                    let actual = offset == plain
                        ? contextPlain(value, seed, &header.pointee)
                        : contextIsolated(value, seed, &header.pointee)
                    precondition(actual == expected, "invalid context at offset \(offset) for \(T.self)")
                }
            }
        }
    }
}

@main
enum ContextProbe {
    static func main() {
        weak var observed: Reference?
        do {
            let ref = Reference(91)
            observed = ref
            let wide = Wide(lanes: SIMD2(29, 41), reference: ref, text: String(repeating: "ξ", count: 30))
            check(Tiny(byte: 11))
            check(ref)
            check(wide)
            check(Wrapped(base: wide))
        }
        precondition(observed == nil, "borrowed capture leaked")
        print("P29 generic closure contexts passed")
    }
}

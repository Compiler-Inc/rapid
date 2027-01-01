public protocol Transform {
    func transform(left input: UInt64) -> UInt64
    func transform(right input: UInt64) -> UInt64
}

extension Transform {
    // This default implementation needs both the size of Self and its
    // witness for the other requirement.
    @inline(never)
    public func transform(right input: UInt64) -> UInt64 {
        transform(left: ~input) &+ UInt64(MemoryLayout<Self>.stride)
    }
}

@_silgen_name("witness_apply")
func witnessApply<T: Transform>(_ value: T, _ n: UInt64) -> UInt64

private struct Tiny: Transform {
    let byte: UInt8
    func transform(left x: UInt64) -> UInt64 { x &+ UInt64(byte) }
    func transform(right x: UInt64) -> UInt64 { x &* 17 ^ UInt64(byte) }
}

private struct Wide: Transform {
    let lanes: SIMD2<UInt64>
    let label: String
    func transform(left x: UInt64) -> UInt64 { (x ^ lanes[0]) &* lanes[1] }
    func transform(right x: UInt64) -> UInt64 { x &+ UInt64(label.utf8.count) }
}

private struct Wrapped<Base: Transform>: Transform {
    let base: Base
    let offset: UInt64
    func transform(left x: UInt64) -> UInt64 { base.transform(right: x) &- offset }
}

private final class Recorder: Transform {
    var calls: [UInt8] = []
    func transform(left x: UInt64) -> UInt64 {
        calls.append(1)
        return x &* 31
    }
    func transform(right x: UInt64) -> UInt64 {
        calls.append(2)
        return x ^ 0x1234
    }
}

private final class Observation {
    weak var recorder: Recorder?
}

@main
enum WitnessProbe {
    private static let inputs: [UInt64] = [0, 1, .max, 1 << 63] +
        (1...128).map { UInt64($0) &* 0x9e37_79b9_7f4a_7c15 }

    @inline(never)
    private static func check<T: Transform>(_ value: T) {
        for n in inputs {
            let expected = value.transform(left: value.transform(right: n))
            precondition(witnessApply(value, n) == expected, "wrong witness result for \(T.self)")
        }
    }

    @inline(never)
    private static func checkReference(_ observation: Observation) {
        let recorder = Recorder()
        observation.recorder = recorder
        for n in inputs {
            recorder.calls.removeAll(keepingCapacity: true)
            precondition(witnessApply(recorder, n) == (n ^ 0x1234) &* 31)
            precondition(recorder.calls == [2, 1], "witness calls out of order")
        }
    }

    static func main() {
        let tiny = Tiny(byte: 29)
        let wide = Wide(lanes: SIMD2(0x1729, 53), label: String(repeating: "λ", count: 29))
        check(tiny)
        check(wide)
        check(Wrapped(base: tiny, offset: 13))
        check(Wrapped(base: wide, offset: 97))
        let observation = Observation()
        checkReference(observation)
        precondition(observation.recorder == nil, "borrowed self leaked")
        print("P29 overloaded protocol witness calls passed")
    }
}

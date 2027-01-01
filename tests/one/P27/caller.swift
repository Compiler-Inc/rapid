@_silgen_name("host_add")
public func hostAdd(_ a: Int64, _ b: Int64) -> Int64 { a &+ b }

@_silgen_name("probe_sum")
func probeSum(_ a: Int64, _ b: Int64) -> Int64

@_silgen_name("probe_call")
func probeCall(_ a: Int64, _ b: Int64) -> Int64

@_silgen_name("probe_pick")
func probePick(_ first: Bool, _ a: Int64, _ b: Int64) -> Int64

@_silgen_name("probe_mixed")
func probeMixed(_ f0: Bool, _ w0: Int64, _ f1: Bool, _ w1: Int64,
                _ f2: Bool, _ w2: Int64, _ f3: Bool, _ w3: Int64,
                _ f4: Bool, _ f5: Bool, _ w4: Int64, _ w5: Int64) -> Int64

@_silgen_name("probe_swap")
func probeSwap(_ a: Int64, _ b: Int64) -> (Int64, Int64)

@_silgen_name("probe_byte")
func probeByte(_ key: UInt8) -> UInt64

@_silgen_name("probe_word")
func probeWord(_ key: UInt64) -> UInt64

@_silgen_name("probe_frame")
func probeFrame() -> Int64

@_silgen_name("probe_far")
func probeFar(_ long: Bool) -> Int64

@main
enum Runner {
    static func main() {
        let cases: [(Int64, Int64)] = [(17, 25), (-77, 11), (.max, 1), (.min, -1), (0, 0)]
        for (a, b) in cases {
            precondition(probeSum(a, b) == a &+ b)
            precondition(probeCall(a, b) == a &+ b)
            precondition(probePick(true, a, b) == a)
            precondition(probePick(false, a, b) == b)
            let (left, right) = probeSwap(a, b)
            precondition(left == b && right == a)
        }
        let words: [Int64] = [11, -22, 33, -44, .min, .max]
        for mask in 0..<64 {
            let flags = words.indices.map { mask & (1 << $0) != 0 }
            let result = probeMixed(flags[0], words[0], flags[1], words[1],
                                    flags[2], words[2], flags[3], words[3],
                                    flags[4], flags[5], words[4], words[5])
            let expected = flags.lastIndex(of: true).map { words[$0] } ?? 0
            precondition(result == expected)
        }
        let keys: [UInt64?] = [255, 1, nil, 177, 7, 128, 35, 0, 2, 250, 10, 127, 85, 14,
                               1 << 63, .max, 4095, 4096, 0xdeca_fbad_8765_4321]
        for input in UInt8.min...UInt8.max {
            let key = UInt64(input)
            let expected = UInt64((keys.firstIndex(of: key) ?? 2) + 1)
            precondition(probeByte(input) == expected)
            precondition(probeWord(key) == expected)
        }
        for key in keys.compactMap({ $0 }) {
            for x in [key &- 1, key, key &+ 1] {
                precondition(probeWord(x) == UInt64((keys.firstIndex(of: x) ?? 2) + 1))
            }
        }
        precondition(probeFrame() == 0x1234_5678_9abc_def0)
        precondition(probeFar(false) == -22)
        precondition(probeFar(true) == 0x1234_5678_9abc_def0)
        print("P27 native calls and branches passed")
    }
}

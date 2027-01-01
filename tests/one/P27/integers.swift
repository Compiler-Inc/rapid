@_silgen_name("integer_add")
func add(_ x: UInt64, _ y: UInt64) -> UInt64

@_silgen_name("integer_step")
func step(_ counter: UInt64, _ command: UInt64) -> UInt64

@_silgen_name("integer_sequence")
func sequence(_ counter: UInt64, _ first: UInt64, _ second: UInt64) -> UInt64

private func expected(_ counter: UInt64, _ command: UInt64) -> UInt64 {
    switch command {
    case 0: return 0
    case 1: return counter &+ 1
    case 2: return counter &* 2
    case 4096: return counter &+ 4096
    case 0x8000_0000_0000_0000: return counter ^ command
    case .max: return counter &- 1
    default: return counter
    }
}

@main
enum IntegerProbe {
    static func main() {
        let high: UInt64 = 1 << 63
        let values: [UInt64] = [0, 1, 17, high - 1, high, high + 1, .max - 1, .max]
        let commands: [UInt64] = [0, 1, 2, 3, 4095, 4096, 4097, high - 1, high, high + 1, .max - 1, .max]
        for x in values {
            for first in commands {
                let y = expected(x, first)
                precondition(add(x, first) == x &+ first)
                precondition(step(x, first) == y, "step(\(x), \(first))")
                for second in commands {
                    precondition(sequence(x, first, second) == expected(y, second),
                                 "sequence(\(x), \(first), \(second))")
                }
            }
        }
        print("P27 integer switches, branch arguments and nested calls passed")
    }
}

var reads = 0
@inline(never)
func loadValue() -> Int {
    reads += 1
    return 27
}

struct Limits {
    static let high: UInt64 = 0xfedc_ba98_7654_3210
    static let low: Int16 = -23
    static let bit = true
    static let delayed = loadValue()
    static var current = 7
}

@inline(never)
func adjust(_ x: Int) -> Int {
    guard Limits.bit else { return 0 }
    return (x + Int(Limits.low)) * Limits.current + Limits.delayed
}
@inline(never)
func combine(_ mask: UInt64) -> UInt64 {
    Limits.high ^ mask
}
precondition(reads == 0)
precondition(adjust(24) == 34 && reads == 1)
Limits.current = -3
precondition(adjust(20) == 36 && reads == 1)
precondition(combine(0x100) == 0xfedc_ba98_7654_3310)
print(adjust(-3), combine(0), reads)

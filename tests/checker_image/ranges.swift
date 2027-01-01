func letter(_ c: Character) -> Bool { "a"..."z" ~= c }
func size(_ n: Int) -> String {
    switch n {
    case ..<0: "below"
    case 0: "none"
    case 1...5: "few"
    case 6..<100: "many"
    default: "lots"
    }
}
func grade(_ d: Double) -> Int {
    switch d {
    case ..<0.5: return 0
    case 0.5..<0.75: return 1
    default: return 2
    }
}
func text(_ s: String) -> Int {
    switch s {
    case "a"..."m": return 1
    case "n"...: return 2
    default: return 3
    }
}
func pair(_ p: (Int, Character)) -> Bool {
    if case (1...3, "a"..."c") = p { return true }
    return false
}
func small(_ b: UInt8) -> Bool {
    switch b {
    case 0x30...0x39, 0x41...0x46: return true
    default: return false
    }
}
let inside = 1...5 ~= 3
let byte = (0...9) ~= UInt8(3)
let chars = "a"..."z"
let some: Int? = 4
switch some {
case 1?: print(1)
case .some(2...9): print(2)
case nil: print(3)
default: print(4)
}
print(letter("b"), size(3), grade(0.6), text("q"), pair((2, "b")), small(0x41), inside, byte, chars.contains("c"))

// The bounds of a range of literals wait for a type.
func inside(_ x: Double, _ y: UInt8, _ c: Character) -> Bool {
    (0...1).contains(x) && (0..<9).contains(y) && ("a"..."z").contains(c)
}
func clamp<T: Comparable>(_ x: T, _ r: ClosedRange<T>) -> T { min(max(x, r.lowerBound), r.upperBound) }
let clamped: (Double, Double) = (clamp(1.7, 0...1), clamp(-3, 0...1.5))

// A closure is looked at when the types of its parameters are known.
struct Bytes {
    init(_ other: Bytes) {}
    init<S: Sequence>(_ s: S) where S.Element == UInt8 {}
}
let tenBytes = Bytes((0..<10).map { UInt8($0 * 3) })

// What T.Magnitude is does not depend on the box that takes the result.
func size<T: BinaryInteger>(_ a: T, _ b: T) -> T.Magnitude { a.magnitude }
print(size(48, -36), size(Int8.min, 0))

struct Ring: RandomAccessCollection {
    var storage: [Int]
    var startIndex: Int { 0 }
    var endIndex: Int { storage.count }
    subscript(i: Int) -> Int { storage[i] }
}
print(Ring(storage: [1]).indices, Ring(storage: [1]).index(after: 0))

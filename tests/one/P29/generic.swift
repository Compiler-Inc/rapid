public protocol Checked {
    func measure() -> UInt64
}

struct Small: Checked {
    let n: UInt8
    func measure() -> UInt64 { UInt64(n) + 100 }
}

final class Marker {
    let n: UInt64
    init(_ n: UInt64) { self.n = n }
}

struct Wide: Checked {
    let a, b, c, d: UInt64
    let marker: Marker
    func measure() -> UInt64 { a + b + c + d + marker.n }
}

final class RefCell<T: Checked> {}
struct ValueCell<T: Checked> {
    let payload: T

    @_silgen_name("recover_value")
    func recoverValue(_ box: RefCell<T>, _ value: T) -> UInt64
}

@_silgen_name("value_host")
public func valueHost<T: Checked>(_ x: T) -> UInt64 {
    UInt64(MemoryLayout<T>.size) << 32 | x.measure()
}

@_silgen_name("pack_host")
public func packHost<each T>(_ values: repeat each T) -> UInt64 {
    var digest: UInt64 = 5
    for item in repeat each values {
        digest = digest &* 257 &+ UInt64(MemoryLayout.size(ofValue: item))
        if let checked = item as? any Checked { digest &+= checked.measure() }
    }
    return digest
}

@_silgen_name("second_pack")
func secondPack<each A, each B>(_ pairs: repeat (each A, each B), forwarded: repeat each B) -> UInt64

@_silgen_name("register_host")
public func registerHost<T: Checked, U: Checked>(_ x: T, _ y: U) -> UInt64 {
    let bytes = UInt64(MemoryLayout<T>.size * 256 + MemoryLayout<U>.size)
    return bytes * 1000000 + x.measure() * 1000 + y.measure()
}

@_silgen_name("stack_host")
public func stackHost<T: Checked, U: Checked>(_ x: T, _ y: U, _ a: UInt64, _ b: UInt64,
    _ c: UInt64, _ d: UInt64, _ e: UInt64, _ f: UInt64, _ g: UInt64) -> UInt64 {
    precondition([a, b, c, d, e, f, g] == [11, 22, 33, 44, 55, 66, 77])
    return registerHost(x, y)
}

@_silgen_name("copy_host")
public func hostCopy<T: Checked>(_ x: T) -> T { x }

@_silgen_name("pair_registers")
func pairRegisters<T: Checked, U: Checked>(_ x: T, _ y: U) -> UInt64

@_silgen_name("pair_stack")
func pairStack<T: Checked, U: Checked>(_ x: T, _ y: U, _ a: UInt64, _ b: UInt64,
    _ c: UInt64, _ d: UInt64, _ e: UInt64, _ f: UInt64, _ g: UInt64) -> UInt64

@_silgen_name("generic_copy")
func genericCopy<T: Checked>(_ x: T) -> T

@main
struct Probe {
    @inline(never)
    static func check<T: Checked, U: Checked>(_ x: T, _ y: U) {
        let expected = registerHost(y, x)
        precondition(pairRegisters(x, y) == expected)
        precondition(pairStack(x, y, 11, 22, 33, 44, 55, 66, 77) == expected)
        precondition(genericCopy(x).measure() == x.measure())
        precondition(ValueCell(payload: x).recoverValue(RefCell<T>(), x) == valueHost(x))
    }

    static func main() {
        weak var witness: Marker?
        do {
            let small = Small(n: 9)
            let wide = Wide(a: 11, b: 12, c: 13, d: 14, marker: Marker(75))
            witness = wide.marker
            check(small, wide)
            check(wide, small)
            precondition(secondPack((UInt16(3), wide), forwarded: wide) == packHost(wide))
            precondition(secondPack((UInt32(4), wide), (UInt16(5), Small(n: 7)),
                                    forwarded: wide, small) == packHost(wide, small))
            precondition(secondPack((UInt64(1), small), (UInt8(2), wide), (UInt16(3), small),
                                    forwarded: small, wide, small) == packHost(small, wide, small))
            let copy = genericCopy(wide)
            precondition(copy.marker === wide.marker)
        }
        precondition(witness == nil)
        print("P29 generic arguments, witnesses, indirect results, recovery and pack forwarding passed")
    }
}

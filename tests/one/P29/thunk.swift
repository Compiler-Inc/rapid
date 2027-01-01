public protocol Fold {
    func combine(_ a: UInt64) -> UInt64
    func combine(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64,
                 _ e: UInt64, _ f: UInt64, _ g: UInt64, _ h: UInt64) -> UInt64
}

extension Fold {
    public func combine(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64,
                        _ e: UInt64, _ f: UInt64, _ g: UInt64, _ h: UInt64) -> UInt64 {
        let lhs = (a &+ b &* 3) ^ (c &+ d &* 5)
        let rhs = (e &+ f &* 7) ^ (g &+ h &* 11)
        return combine(lhs &* 13 &+ rhs) ^ UInt64(MemoryLayout<Self>.size)
    }
}

struct Small: Fold {
    let key: UInt8
    func combine(_ a: UInt64) -> UInt64 { a &+ UInt64(key) }
}

struct Large: Fold {
    let key: SIMD4<UInt64>
    func combine(_ a: UInt64) -> UInt64 { (a ^ key[1]) &* key[2] &+ key[3] }
}

@_silgen_name("through_registers")
func registers<T: Fold>(_ n: UInt64, _ selfValue: T) -> UInt64

@_silgen_name("through_stack")
func stack<T: Fold>(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64,
                    _ e: UInt64, _ f: UInt64, _ g: UInt64, _ h: UInt64, _ selfValue: T) -> UInt64

@main
enum Dispatch {
    @inline(never)
    static func check<T: Fold>(_ x: T) {
        for i in UInt64(0)...255 {
            let n = i &* 0x9e37_79b9_7f4a_7c15
            precondition(registers(n, x) == x.combine(n))
            let value = stack(n, ~i, 13, ~n, 17, i, .max, 19, x)
            precondition(value == x.combine(n, ~i, 13, ~n, 17, i, .max, 19))
        }
    }

    static func main() {
        check(Small(key: 53))
        check(Large(key: SIMD4(3, 5, 7, 11)))
        print("P29 dispatch entries with register and stack witness tables passed")
    }
}

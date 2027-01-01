public protocol Check {
    func checksum() -> UInt64
}

public final class Token {}

open class Prefix {
    public let token = Token()
    public init() {}
}

open class Root<T: Check>: Prefix {}
final class Leaf<T: Check>: Root<T> {}

@_silgen_name("class_key_object")
func fromObject<T: Check>(_ source: Root<T>, _ value: T) -> UInt64

@_silgen_name("class_key_metatype")
func fromMetatype<T: Check>(_ source: Root<T>.Type, _ value: T) -> UInt64

@inline(never)
@_silgen_name("class_key_host")
public func host<T: Check>(_ value: T) -> UInt64 {
    let layout = UInt64(MemoryLayout<T>.size) << 48 | UInt64(MemoryLayout<T>.alignment) << 40
    return value.checksum() ^ layout
}

private struct Small: Check {
    let n: UInt8
    func checksum() -> UInt64 { UInt64(n) &* 73 }
}

private struct Wide: Check {
    let lanes: SIMD2<UInt64>
    let text: String
    func checksum() -> UInt64 { (lanes[0] &* lanes[1]) ^ UInt64(text.utf8.count) }
}

// This subclass has no generic arguments of its own.
private final class Fixed: Root<Small> {}

@main
enum ClassKeyProbe {
    @inline(never)
    private static func check<T: Check>(_ source: Root<T>, _ value: T) {
        let expected = host(value)
        precondition(fromObject(source, value) == expected)
        precondition(fromMetatype(type(of: source), value) == expected)
    }

    private static func exercise<T: Check>(_ value: T) {
        check(Root<T>(), value)
        weak var token: Token?
        do {
            let leaf = Leaf<T>()
            token = leaf.token
            check(leaf, value)
        }
        precondition(token == nil)
    }

    static func main() {
        let small = Small(n: 59)
        exercise(small)
        exercise(Wide(lanes: SIMD2(0x9172_00ab, 91), text: String(repeating: "µ", count: 51)))
        check(Fixed(), small)
        print("P29 class generic keys recovered from instances and metatypes")
    }
}

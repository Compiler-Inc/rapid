@frozen public struct Payload: Equatable {
    public let a, b, c, d, e: UInt64
}

open class Root {
    public init() {}

    @inline(never)
    open func change(_ x: UInt64) -> UInt64 { x &+ 11 }

    @inline(never)
    open class func adjust(_ x: UInt64) -> UInt64 { x &+ 37 }

    @inline(never)
    open func gather(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64, _ e: UInt64,
                     _ f: UInt64, _ g: UInt64, _ h: UInt64, _ i: UInt64, _ j: UInt64) -> Payload {
        let tag: UInt64 = type(of: self) == Root.self ? 13 : 29
        return Payload(a: a &- i, b: b ^ j, c: c &+ f, d: d &- g, e: (e ^ h) &+ tag)
    }
}

extension Root {
    @_silgen_name("entry_change")
    final func entryChange(_ x: UInt64) -> UInt64

    @_silgen_name("entry_adjust")
    final class func entryAdjust(_ x: UInt64) -> UInt64

    @_silgen_name("entry_gather")
    final func entryGather(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64, _ e: UInt64,
                           _ f: UInt64, _ g: UInt64, _ h: UInt64, _ i: UInt64, _ j: UInt64) -> Payload
}

class Branch: Root {
    @inline(never)
    override func change(_ x: UInt64) -> UInt64 {
        (x &* 17) ^ (type(of: self) == Leaf.self ? 91 : 23)
    }

    @inline(never)
    override class func adjust(_ x: UInt64) -> UInt64 {
        (x ^ 53) &+ (self == Leaf.self ? 67 : 19)
    }
}

final class Leaf: Branch {
    var salt: UInt64 = 0

    @inline(never)
    override func gather(_ a: UInt64, _ b: UInt64, _ c: UInt64, _ d: UInt64, _ e: UInt64,
                         _ f: UInt64, _ g: UInt64, _ h: UInt64, _ i: UInt64, _ j: UInt64) -> Payload {
        Payload(a: (a ^ j) &+ salt, b: b &- i, c: c &- h, d: d ^ g, e: e &+ f)
    }
}

@main
enum Probe {
    @inline(never)
    static func check(_ object: Root) {
        let metatype = type(of: object)
        for x: UInt64 in [0, 1, 42, 1 << 63, .max] {
            precondition(object.entryChange(x) == object.change(x))
            precondition(metatype.entryAdjust(x) == metatype.adjust(x))
            let i = x ^ 0x1234_5678_9abc_def0
            let j = x &+ 0xfedc_ba98_7654_3210
            let payload = object.entryGather(x, 2, 3, 5, 7, 11, 13, 17, i, j)
            precondition(payload == object.gather(x, 2, 3, 5, 7, 11, 13, 17, i, j))
        }
    }

    static func main() {
        check(Root())
        check(Branch())
        let leaf = Leaf()
        check(leaf)
        leaf.salt = .max
        check(leaf)
        print("P29 class entries passed for instances and metatypes")
    }
}

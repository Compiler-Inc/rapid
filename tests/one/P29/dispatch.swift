open class Root {
    public var payload: UInt64
    public init(_ payload: UInt64) { self.payload = payload }

    @inline(never)
    open func change(_ x: UInt64) -> UInt64 {
        payload = (payload &+ x) &* 17
        return payload ^ 0xa123
    }

    @inline(never)
    open class func changeStatic(_ x: UInt64) -> UInt64 {
        // A super call changes the lookup class but keeps dynamic Self.
        let tag: UInt64 = self == Root.self ? 1 : self == Branch.self ? 2 : 3
        return x &* 11 &+ tag
    }
}

class Branch: Root {
    @inline(never)
    override func change(_ x: UInt64) -> UInt64 {
        payload = (payload ^ x) &+ 7
        return payload &- 31
    }

    @inline(never)
    override class func changeStatic(_ x: UInt64) -> UInt64 { x ^ 0xbb77 }

    @inline(never)
    final func original(_ x: UInt64) -> UInt64 { super.change(x) }

    @inline(never)
    class func originalStatic(_ x: UInt64) -> UInt64 { super.changeStatic(x) }
}

final class Leaf: Branch {
    @inline(never)
    override func change(_ x: UInt64) -> UInt64 {
        payload = (payload &- x) &* 5
        return ~payload
    }

    @inline(never)
    override class func changeStatic(_ x: UInt64) -> UInt64 { x &+ 0xc731 }
}

@_silgen_name("probe_instance")
func instance(_ receiver: Root, _ x: UInt64) -> UInt64
@_silgen_name("probe_metatype")
func metatype(_ receiver: Root.Type, _ x: UInt64) -> UInt64
@_silgen_name("probe_imported_instance")
func importedInstance(_ receiver: Root, _ x: UInt64) -> UInt64
@_silgen_name("probe_imported_metatype")
func importedMetatype(_ receiver: Root.Type, _ x: UInt64) -> UInt64

// Pass both views of the same receiver, as required by lookup and apply.
@_silgen_name("probe_super_instance")
func superInstance(_ lexical: Branch, _ receiver: Root, _ x: UInt64) -> UInt64
@_silgen_name("probe_super_metatype")
func superMetatype(_ lexical: Branch.Type, _ receiver: Root.Type, _ x: UInt64) -> UInt64

@main
enum DispatchProbe {
    private static let inputs: [UInt64] = [0, 1, .max, 1 << 63, 0xa93d_1234_cdef_5678]

    @inline(never)
    private static func check(_ receiver: Root, _ reference: Root) {
        let cls = type(of: receiver)
        for x in inputs {
            precondition(instance(receiver, x) == reference.change(x))
            precondition(receiver.payload == reference.payload)
            precondition(importedInstance(receiver, x) == reference.change(x))
            precondition(receiver.payload == reference.payload)
            precondition(metatype(cls, x) == cls.changeStatic(x))
            precondition(importedMetatype(cls, x) == cls.changeStatic(x))
        }
    }

    @inline(never)
    private static func checkSuper(_ receiver: Branch, _ reference: Branch) {
        let cls = type(of: receiver)
        for x in inputs {
            precondition(superInstance(receiver, receiver, x) == reference.original(x))
            precondition(receiver.payload == reference.payload)
            precondition(superMetatype(cls, cls, x) == cls.originalStatic(x))
        }
    }

    static func main() {
        check(Root(19), Root(19))
        check(Branch(23), Branch(23))
        check(Leaf(29), Leaf(29))
        checkSuper(Branch(31), Branch(31))
        checkSuper(Leaf(37), Leaf(37))
        print("P29 class, metatype, super and resilient dispatch passed")
    }
}

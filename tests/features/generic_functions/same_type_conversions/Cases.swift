protocol ElemProto {
    associatedtype Value
    var value: Value { get }
}

struct IntElem: ElemProto {
    let value: Int
}

class RootNode {
    let tag: Int
    init(_ tag: Int) { self.tag = tag }
}

final class LeafNode: RootNode {
    let name: String
    init(_ tag: Int, _ name: String) {
        self.name = name
        super.init(tag)
    }
}

struct Twin<A, B> {
    let first: A
    let second: B
}

extension Twin where A == B {
    func swapValues() -> (B, A) {
        (first, second)
    }
    func wrapOptional() -> (B?, A?) {
        (first, second)
    }
    func asList() -> [B] {
        [first, second]
    }
    func passThrough(_ fn: (B) -> A) -> A {
        fn(first)
    }
}

extension Twin where A == Int {
    func takeConcrete(_ x: Int) -> A { x }
    func takeOptConcrete(_ x: Int) -> A? { x }
    func pairWithConcrete(_ x: Int) -> (A, Int) { (x, first) }
}

extension Twin where A == RootNode {
    func fromLeaf(_ leaf: LeafNode) -> A { leaf }
    func fromLeafOpt(_ leaf: LeafNode) -> A? { leaf }
    func fromLeafList(_ leaves: [LeafNode]) -> [A] { leaves }
}

extension Twin where A: RootNode, B == RootNode {
    func upcastFirst() -> B { first }
    func upcastFirstOpt() -> B? { first }
}

extension Twin where A: ElemProto, B == A.Value {
    func extract() -> B { first.value }
    func forwardValue(_ x: A.Value) -> B { x }
    func reverseValue(_ x: B) -> A.Value { x }
}

struct Tagged<T>: ElemProto {
    let value: T
}

extension ElemProto where Self == IntElem {
    static func fromConcrete(_ e: IntElem) -> Self { e }
    func toConcrete() -> IntElem { self }
}

func runSameTypeConversions() -> String {
    let twinInt = Twin(first: 3, second: 7)
    let sw = twinInt.swapValues()
    let opt = twinInt.wrapOptional()
    let list = twinInt.asList()
    let pt = twinInt.passThrough { $0 * 2 }
    let c1 = twinInt.takeConcrete(11)
    let c2 = twinInt.takeOptConcrete(13) ?? 0
    let c3 = twinInt.pairWithConcrete(17)

    let leaf = LeafNode(5, "leaf")
    let root = RootNode(2)
    let twinRoot = Twin(first: root, second: root)
    let r1 = twinRoot.fromLeaf(leaf).tag
    let r2 = twinRoot.fromLeafOpt(leaf)?.tag ?? 0
    let r3 = twinRoot.fromLeafList([leaf]).count

    let twinSub = Twin(first: leaf, second: root)
    let s1 = twinSub.upcastFirst().tag
    let s2 = twinSub.upcastFirstOpt()?.tag ?? 0

    let twinElem = Twin(first: Tagged(value: 29), second: 31)
    let e1 = twinElem.extract()
    let e2 = twinElem.forwardValue(37)
    let e3 = twinElem.reverseValue(41)

    let concrete = IntElem.fromConcrete(IntElem(value: 43)).toConcrete().value

    return "\(sw.0),\(sw.1) \(opt.0 ?? 0),\(opt.1 ?? 0) \(list.count) \(pt) \(c1) \(c2) \(c3.0),\(c3.1) \(r1),\(r2),\(r3) \(s1),\(s2) \(e1),\(e2),\(e3) \(concrete)"
}

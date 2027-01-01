protocol Labelled<Tag> {
    associatedtype Tag
    var tag: Tag { get }
}

struct TagBox<T>: Labelled {
    let tag: T
}

protocol Maker {
    var count: Int { get }
}

struct ConcreteMaker: Maker {
    let count: Int
}

extension Maker where Self == ConcreteMaker {
    static func make(_ n: Int) -> Self {
        let f: () -> Self = { ConcreteMaker(count: n) }
        return f()
    }
}

class BaseItem {
    let id: Int
    init(_ id: Int) { self.id = id }
}

protocol Tagged {
    var label: String { get }
}

final class TaggedItem: BaseItem, Tagged {
    let label: String
    init(_ id: Int, _ label: String) {
        self.label = label
        super.init(id)
    }
}

struct PlainSendable {
    let value: Int
}

@MainActor
class ActorBound {
    nonisolated let code: Int
    nonisolated init(_ code: Int) { self.code = code }
}

final class ActorBoundSub: ActorBound {}

struct SamePair<T, U> {
    let a: T
    let b: U
}

extension SamePair where T == U {
    func flip() -> (U, T) {
        let id: (T) -> U = { $0 }
        return (id(a), b)
    }
}

struct IntWrap<T> {
    let value: T
}

extension IntWrap where T == Int {
    func doubled() -> T {
        let make: () -> T = { self.value * 2 }
        return make()
    }
}

func upcastParam<T: BaseItem>(_ x: T) -> BaseItem { x }
func eraseClassComp<T: BaseItem & Tagged>(_ x: T) -> any BaseItem & Tagged { x }
func eraseLabelled<T: Labelled>(_ x: T) -> any Labelled<T.Tag> { x }
func eraseLabelledInt<T: Labelled>(_ x: T) -> any Labelled<Int> where T.Tag == Int { x }
func eraseImplicitSendable(_ p: PlainSendable) -> any Sendable { p }
func eraseActorParam<T: ActorBound>(_ x: T) -> any Sendable { x }

#if swift(<6)
protocol MarkerBase {
    var name: String { get }
}
struct Unmarked: MarkerBase {
    var name: String
}
func eraseSwift5Sendable<T>(_ x: T) -> any Sendable { x }
func eraseSwift5Comp<T: MarkerBase>(_ x: T) -> any MarkerBase & Sendable { x }
func eraseSwift5Array<T>(_ xs: [T]) -> [any Sendable] { xs }
func swift5Check() -> String {
    let a = eraseSwift5Sendable(Unmarked(name: "s5"))
    let b = eraseSwift5Comp(Unmarked(name: "s5c"))
    let c = eraseSwift5Array([Unmarked(name: "s5a")])
    return "\((a as! Unmarked).name) \(b.name) \(c.count)"
}
#else
func swift5Check() -> String {
    "s5 s5c 1"
}
#endif

func runParamConversions() -> String {
    let flipped = SamePair(a: 3, b: 4).flip()
    let doubled = IntWrap(value: 7).doubled()
    let made: ConcreteMaker = .make(5)
    let item = TaggedItem(8, "t")
    let up = upcastParam(item)
    let comp = eraseClassComp(item)
    let er1 = eraseLabelled(TagBox(tag: 99))
    let er2 = eraseLabelledInt(TagBox(tag: 42))
    let p = eraseImplicitSendable(PlainSendable(value: 11))
    let ac = eraseActorParam(ActorBoundSub(22))
    let acCode = (ac as! ActorBound).code
    let pVal = (p as! PlainSendable).value
    return "\(flipped.0),\(flipped.1) \(doubled) \(made.count) \(up.id) \(comp.label) \(er1.tag) \(er2.tag) \(pVal) \(acCode) \(swift5Check())"
}

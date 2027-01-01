protocol Source: AnyObject {}
class Root: Source {}
final class Leaf: Root {}

protocol Sink {
    associatedtype Owner: Source
    func receive(_ owner: Owner)
}

final class Handler<Owner: Source> {
    init(code: Int) {}
    convenience init() { self.init(code: 0) }
}
extension Handler: Sink {
    func receive(_ owner: Owner) {}
}

func install<S: Sink>(_ sink: S) where S.Owner: Root {
    print(S.Owner.self)
}

protocol Pair {
    associatedtype First: Source
    associatedtype Second: Source
}
struct Shared<T: Source>: Pair {
    typealias First = T
    typealias Second = T
}

func inspect<P: Pair>(_ pair: P) where P.First: Leaf, P.Second: Root {
    print(P.First.self, P.Second.self)
}

install(Handler())
install(Handler<Leaf>())
inspect(Shared())

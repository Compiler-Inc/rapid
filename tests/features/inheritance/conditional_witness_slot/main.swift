protocol Feed { associatedtype Item }
struct Source: Feed { typealias Item = Int }
struct Wrapped<S: Feed>: Feed where S.Item == Int {
    typealias Item = [String]
}
class Base<T: Feed> {
    init<C: Sequence>(_ value: T.Item, _ source: C, _ feed: T) where C.Element == T.Item {
        print("base")
    }
    func use(_ x: T.Item) { print("unused") }
}
class Child<S: Feed>: Base<Wrapped<S>> where S.Item == Int {
    init() { super.init(["a"], [["b"]], Wrapped<S>()) }
    override func use(_ x: [String]) { print(x.count) }
}
let x: Base<Wrapped<Source>> = Child<Source>()
x.use(["a", "b"])

protocol RequestShape {
    associatedtype Item
    associatedtype Key: Hashable
}
struct IntRequest<T>: RequestShape {
    typealias Item = T
    typealias Key = Int
}
class Broker<T, R: RequestShape, K: Hashable> where R.Item == T, R.Key == K {
    init(requestType: R.Type) {}
    func accept(_ r: R) {}
    func cancel(_ key: K) {}
}
extension Broker where R == IntRequest<T> {
    convenience init() {
        self.init(requestType: IntRequest<T>.self)
    }
    func run(_ r: R) {
        self.accept(r)
        self.cancel(42)
    }
}
let b = Broker<String, IntRequest<String>, Int>()
b.run(IntRequest<String>())
print("ok")

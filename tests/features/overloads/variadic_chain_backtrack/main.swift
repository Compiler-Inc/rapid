protocol Thenable {
    associatedtype T
}

struct Promise<T>: Thenable {
    typealias T = T
    let value: T
    init(_ value: T) { self.value = value }
    func done(_ body: @escaping (T) throws -> Void) -> Promise<Void> {
        try? body(value)
        return Promise<Void>(())
    }
    func silenceWarning() {}
}

func when<U: Thenable>(fulfilled thenables: [U]) -> Promise<[U.T]> { fatalError() }
func when(fulfilled thenables: [any Thenable]) -> Promise<[Any]> { fatalError() }
func when<U: Thenable>(fulfilled promises: U...) -> Promise<Void> where U.T == Void { Promise<Void>(()) }
func when<U: Thenable>(fulfilled promises: [U]) -> Promise<Void> where U.T == Void { Promise<Void>(()) }
func when<U: Thenable, V: Thenable>(fulfilled pu: U, _ pv: V) -> Promise<(U.T, V.T)> { fatalError() }
func when<U: Thenable, V: Thenable, W: Thenable>(fulfilled pu: U, _ pv: V, _ pw: W) -> Promise<(U.T, V.T, W.T)> { fatalError() }
func when<U: Thenable, V: Thenable, W: Thenable, X: Thenable>(fulfilled pu: U, _ pv: V, _ pw: W, _ px: X) -> Promise<(U.T, V.T, W.T, X.T)> {
    Promise(((pu as! Promise<U.T>).value, (pv as! Promise<V.T>).value, (pw as! Promise<W.T>).value, (px as! Promise<X.T>).value))
}

final class Counter {
    var count = 0
    func fulfill() { count += 1 }
}

let c = Counter()
let v1 = Promise(())
let v2 = Promise(())
let v3 = Promise(())
let v4 = Promise(())
when(fulfilled: v1, v2, v3, v4).done(c.fulfill).silenceWarning()
when(fulfilled: v1, v2, v3).done { c.fulfill() }.silenceWarning()

var sum = 0
when(fulfilled: Promise(1), Promise(2), Promise(3), Promise(4)).done { a, b, c, d in
    sum = a + b + c + d
}.silenceWarning()

print(c.count, sum)

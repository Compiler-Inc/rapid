struct Pair<A: Sequence, B: Sequence> where A.Element == B.Element {
    var a: A
    var b: B
    init(_ a: A, _ b: B) { self.a = a; self.b = b }
}

struct Unique<T: Sequence> where T.Element: Hashable {
    var items: T
    init(_ items: T) { self.items = items }
    func count() -> Int { Set(items).count }
}

// X is the element of C; V is Hashable, because [V].Element and [[V]].Element have to be.
func both<X, C: Sequence>(_ p: Pair<[X], C>) -> Int { p.a.count }
func unique<V>(_ u: Unique<[V]>) -> Int { u.count() }
func uniqueRows<V>(_ u: Unique<[[V]]>) -> Int { u.count() }

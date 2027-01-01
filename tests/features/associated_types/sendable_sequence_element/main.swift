struct Count<S> where S: Sequence & Sendable, S.Element: Sendable {
    let total: Int

    init(sequence: S, convert: (S.Element) -> [any Sendable]) {
        total = sequence.map(convert).reduce(0) { $0 + $1.count }
    }

    init<K, V>(_ items: [K: V]) where S == [K: V] {
        self.init(sequence: items) { [$0.key, $0.value, $0] }
    }

    init<A, B>(pairs: S) where S.Element == (A, B) {
        self.init(sequence: pairs) { [$0.0, $0.1] }
    }

    init<L: Collection, R: Collection>(_ left: L, _ right: R) where S == Zip2Sequence<L, R> {
        self.init(sequence: zip(left, right)) { [$0.0, $0.1] }
    }
}

print(Count([1: "a", 2: "b"]).total)
print(Count(pairs: [(1, "b")]).total)
let left = [1, 2]
let right = [true, false]
print(Count<Zip2Sequence<[Int], [Bool]>>(left, right).total)

protocol Base {}
protocol Owner: Base {
    associatedtype Item
}

struct PairBox<O: Owner, V> {
    let value: V
}

extension Owner {
    typealias Wrap<V> = PairBox<Self, V>
}

protocol OptionalLike {
    associatedtype WrappedValue
}
extension Optional: OptionalLike {
    typealias WrappedValue = Wrapped
}

struct Sample: Owner {
    typealias Item = Int
    let wrapped: Wrap<String>
}

func useQualified<O: Owner>(_ w: O.Wrap<Int>) -> Int { w.value }
func checkOpt<T: Sendable>(_ opt: T?) -> Bool where T?: OptionalLike { true }

let s = Sample(wrapped: PairBox(value: "hi"))
print(s.wrapped.value)
print(useQualified(PairBox<Sample, Int>(value: 42)))
print(checkOpt(Optional(1)))

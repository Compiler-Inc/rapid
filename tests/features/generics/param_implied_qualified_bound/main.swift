protocol Fields {}
protocol Base: Fields {}
protocol Entity: Base { associatedtype Key }

struct CompositeFilter<E: Entity> where E.Key: Fields {
    let tag: String
}

struct Builder<E: Base> {
    func apply(_ filter: CompositeFilter<E>) -> String where E.Key: Fields {
        self.apply(E.self, filter)
    }
    func apply<J: Base>(_ type: J.Type, _ filter: CompositeFilter<J>) -> String where J.Key: Fields {
        filter.tag
    }
}

struct PairKey: Fields {}
struct Record: Entity { typealias Key = PairKey }

print(Builder<Record>().apply(CompositeFilter<Record>(tag: "matched")))

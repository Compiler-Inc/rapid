protocol Accumulator {
    static var zero: Self { get }
    mutating func combine(_ other: Self)
}

protocol WeightProvider<Weight> {
    associatedtype Weight: Accumulator
    var weight: Weight { get }
}

struct Tally: Accumulator {
    var value: Int
    static var zero: Tally { Tally(value: 0) }
    mutating func combine(_ other: Tally) {
        value += other.value
    }
}

struct Cargo: WeightProvider {
    var weight: Tally
}

struct Bin<Element: WeightProvider> {
    typealias Weight = Element.Weight
    var items: [Element]

    func withItems<R>(_ body: ([Element]) -> R) -> R {
        body(items)
    }

    func withItemsWeight(_ body: ([Element]) -> Weight) -> Weight {
        body(items)
    }

    func fallbackWeight() -> Weight {
        withItemsWeight { _ in .zero }
    }

    func totalWeight() -> Weight {
        withItems { list in
            list.reduce(into: .zero) { $0.combine($1.weight) }
        }
    }

    func directWeight() -> Weight {
        withItemsWeight { list in
            list.reduce(into: .zero) { $0.combine($1.weight) }
        }
    }
}

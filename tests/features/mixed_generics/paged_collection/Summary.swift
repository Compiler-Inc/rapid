protocol Weighted {
    associatedtype Weight: Numeric & Comparable
    var weight: Weight { get }
}

struct Sack: Weighted, Hashable {
    var label: String
    var weight: Double
}

struct Coin: Weighted, Hashable {
    var weight: Int
}

extension Sequence where Element: Weighted {
    func totalWeight() -> Element.Weight {
        return reduce(0) { $0 + $1.weight }
    }
}

func pageWeights<C: Collection>(_ items: C, size: Int) -> [C.Element.Weight] where C.Element: Weighted {
    var result: [C.Element.Weight] = []
    for page in items.paged(by: size) {
        result.append(page.totalWeight())
    }
    return result
}

func distinctPages(_ coins: [Coin], size: Int) -> Int {
    return Set(coins.paged(by: size).map { $0.elements }).count
}

protocol Describable {
    func tag() -> Int
}

struct Item: Hashable, Comparable, Describable {
    var k: Int
    var name: String
    static func < (lhs: Item, rhs: Item) -> Bool {
        return lhs.k != rhs.k ? lhs.k < rhs.k : lhs.name < rhs.name
    }
    func tag() -> Int { return k * 10 + name.utf8.count }
}

final class RefItem: Describable {
    let v: Int
    init(_ v: Int) { self.v = v }
    func tag() -> Int { return v + 100 }
}

enum EnumItem: Describable {
    case a(Int), b
    func tag() -> Int {
        switch self {
        case .a(let n): return n
        case .b: return -5
        }
    }
}

func maxVal<T: Comparable>(_ xs: [T]) -> T {
    var m = xs[0]
    for i in 1..<xs.count { if xs[i] > m { m = xs[i] } }
    return m
}

func sumAll<T: Numeric>(_ xs: [T]) -> T {
    var s: T = 0
    for x in xs { s += x }
    return s
}

func countDistinct<T: Hashable>(_ xs: [T]) -> Int {
    var s: Set<T> = []
    for x in xs { s.insert(x) }
    return s.count
}

print("max:\(maxVal([3, 9, 2, 7])),\(maxVal([1.5, 4.2, 3.1])),\(maxVal(["a", "z", "m"]))")
print("sum:\(sumAll([1, 2, 3, 4])),\(sumAll([0.5, 1.5, 2.0]))")
print("dist:\(countDistinct([1, 2, 1, 3, 2])),\(countDistinct(["a", "b", "a"]))")

let items = [Item(k: 2, name: "bb"), Item(k: 1, name: "a"), Item(k: 2, name: "bb")]
print("item:\(maxVal(items).tag()),\(countDistinct(items))")

let ex: [any Describable] = [Item(k: 3, name: "hi"), RefItem(7), EnumItem.a(11), EnumItem.b]
print("ex:\(ex.map { $0.tag() }.reduce(0, +))")

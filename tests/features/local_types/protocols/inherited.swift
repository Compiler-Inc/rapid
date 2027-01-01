protocol Plain { var plain: Int { get } }

/* A protocol of the function above one and in one, and class-bound members through any P. */
func inherited(_ n: Int) -> [Int] {
    protocol Counted: Plain { var count: Int { get } }
    protocol Weighed: Counted {
        associatedtype Part: Counted
        var part: Part { get }
        func weight() -> Int
    }
    struct Leaf: Counted { var count: Int; var plain: Int { -count } }
    struct Branch: Weighed {
        var part: Leaf
        var count: Int { part.count + 1 }
        var plain: Int { 100 }
        func weight() -> Int { count * n(part) }
        func n(_ leaf: Leaf) -> Int { leaf.count }
    }
    func all<T: Weighed>(_ t: T) -> [Int] { [t.plain, t.count, t.part.count, t.part.plain, t.weight()] }
    let some: any Weighed = Branch(part: Leaf(count: n)), one: any Counted = some
    return all(Branch(part: Leaf(count: n + 1))) + [some.weight(), some.count, some.plain, one.count, one.plain]
}

class Base { var held = 2 }
protocol Based: Base { func twice() -> Int }
final class Derived: Base, Based { func twice() -> Int { held * 2 } }

func through(_ x: any Based) -> Int {
    x.held += 5
    return x.twice() + x.held
}

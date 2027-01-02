class Value {
    let n: Int
    required init(_ n: Int) { self.n = n }
    static var start: Self { Self(3) }
    class var next: Self? { Self(4) }
    var again: Self { self }
    var missing: Self? { nil }
}

final class Child: Value {
    var twice: Int { n * 2 }
}

let first: Child = Child.start
let second: Child? = Child.next
print(first.twice, second?.twice ?? -1)
print(first.again === first, first.missing == nil)
print(type(of: first), type(of: Value.start))

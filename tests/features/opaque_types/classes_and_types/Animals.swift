protocol Named {
    static var kind: String { get }
    var legs: Int { get }
}

class Animal {
    var age = 3
    required init() {}
    func older() -> some Animal { Horse(age + 1) }
}

final class Horse: Animal, Named {
    static var kind: String { "horse" }
    var legs: Int { 4 * age }
    convenience init(_ age: Int) { self.init(); self.age = age }
}

struct Table: Named {
    static var kind: String { "table" }
    var legs = 4
}

// The callers see a class, a class with a protocol, any class at all, and a type.
func animal() -> some Animal { Animal() }
func named() -> some Animal & Named { Horse() }
func object() -> some AnyObject { Horse(9) }
func furniture() -> (some Named).Type { Table.self }

struct Stable {
    var first: some Animal & Named { Horse(2) }
    var kinds: [(some Named).Type] { [Table.self, Table.self] }
}

func show(_ title: String, _ type: Any.Type) {
    print(title, String(reflecting: type))
}

show("alias", Boxed<Int>.self)
show("swapped", Swapped<String, Int>.self)
show("inner", Box<Int>.Lid.self)
show("inner of inner", Box<Int>.Label<String>.self)
show("inner alias", Box<Int>.Items.self)
show("inner alias with arguments", Box<Int>.Pair<Bool>.self)
show("any", (any Shape).self)
show("any behind an alias", AnyShape.self)
show("metatype of any", (any Shape).Type.self)
show("any metatype", (any Shape.Type).self)
show("Any", Any.self)
show("Any.Type", Any.Type.self)
show("function", ((Int, inout String) throws -> [Int]).self)
show("async function", ((@escaping Action) async -> Int?).self)
show("Sendable function", (@Sendable (Int) -> String).self)
show("shared", Reader.self)
show("borrowing", Borrower.self)
show("tuple", (first: Int, second: String).self)
print(inside(3))
print(elements("abc"))

let kinds: [any Shape.Type] = [Square.self, Circle.self]
for kind in kinds {
    print(type(of: kind.init()), kind)
}
print(MemoryLayout<(UInt8, Int)>.size, MemoryLayout<any Shape>.size, MemoryLayout<Box<Int>.Lid>.size)
print(type(of: (3, "three")), type(of: 3))

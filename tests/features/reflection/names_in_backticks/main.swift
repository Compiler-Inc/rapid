for value in values() {
    let type = type(of: value), mirror = Mirror(reflecting: value)
    print(type, String(reflecting: type), value is any `a protocol`, (value as? any `a protocol`)?.`do it`() ?? "-")
    print("  by name:", _mangledTypeName(type).flatMap { _typeByName($0) } == type)
    if !(value is `some class`) { print("  \(value)") }
    for child in mirror.children { print("  \(child.label ?? "-") = \(child.value)") }
}
print(pair(Int.self), pairs(Bool.self))
print(pair(Int.self) == (`a b`: Int, c: Int).self, pair(Int.self) == (a: Int, b: Int).self)
print(boxed(7) is (`a b`: Int, c: Int), boxed(8))

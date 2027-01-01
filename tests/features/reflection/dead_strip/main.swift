for value in values() {
    let type = type(of: value)
    print(type)
    print("  greets:", (value as? any Greets)?.hi() ?? "no")
    print("  named:", value is any Named)
    print("  by name:", _mangledTypeName(type).flatMap { _typeByName($0) } == type)
    for child in Mirror(reflecting: value).children { print("  \(child.label ?? "-"): \(child.value)") }
}

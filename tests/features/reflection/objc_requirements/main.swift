func show(_ value: Any) {
    let type = type(of: value)
    print(type, (value as? any CustomStringConvertible)?.description ?? "no text",
          _mangledTypeName(type).flatMap { _typeByName($0) } == type)
    for child in Mirror(reflecting: value).children { print("  \(child.label ?? "-"): \(Swift.type(of: child.value))") }
}
show(describe(Full()))
print(type(of: describe(Plain())), describe(Plain()) is any CustomStringConvertible)
show(Choice.one(Full()))
show(Choice<Full>.none)
show(Keeper(Full()).kept.part() as any Shown is Plain)
print(type(of: parts(Full())))
let values: [Any] = [Plain(), Full(), 1]
for value in values { print((value as? any Shown)?.shown() ?? "-", (value as? any Both)?.count() ?? 0, (value as AnyObject) is any Named) }
print(_typeByName("1M6HolderVy1M5PlainCG").map { "\($0)" } ?? "nil", _typeByName("1M6HolderVySiG") == nil)

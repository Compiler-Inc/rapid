func describe(_ value: `class`) -> String {
    let kind = value is Counter ? "counter" : value is Box<String> ? "box" : "plain"
    return "\(kind) \(value.count) \(value.doubled())"
}

func report() {
    let counter = Counter()
    counter.count = 5
    for value in [counter, Box("x"), `class`()] { print(describe(value)) }
    let anything: Any = counter
    print(anything is `class`, (anything as? `class`)?.count ?? 0, anything is Shapes.`class`)
    print(counter.answer())

    let shape: Shapes.`class` = Square()
    print(shape.sides(), Shapes.`class`().sides())
    print(Level.high.rawValue)

    let shared: any Shared = Total()
    shared.total += 6
    print(shared.total, MemoryLayout<any Shared>.size)
}

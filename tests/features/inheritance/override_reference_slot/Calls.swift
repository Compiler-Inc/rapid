public func fromParent(_ p: Parent<Item>, _ x: Item) {
    print(p.read(x), p.pair(x, 10), p.make()?.value ?? 0)
}

public func fromChild(_ c: Child, _ x: Item) {
    print(c.read(x), c.read(nil), c.pair(x, nil), c.pair(nil, nil), c.make().value)
}

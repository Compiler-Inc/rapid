for first in [true, false] {
    print("first", first)
    literalBesideOptional(first, 6, 2.5, nil)
    literalBesideOptional(first, nil, nil, "s")
    valueBesideOptional(first, 5, nil, "s")
    literals(first, 1.5, 7)
    classes(first, Cat(), Dog())
    inOptionalBox(first, 5, nil, 2.5)
    inProtocolBox(first, 5, "six")
    byIf(first, 3, nil, 2.5)
    show("returned", pick(first, 8))
}
for k in 0..<4 { bySwitch(k, 4, nil) }

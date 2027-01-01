func kinds(_ first: Bool, _ part: Substring, _ small: UInt8, _ number: Double, _ maybe: Double?) {
    show("text, Substring", first ? "l" : part)
    show("whole, UInt8", first ? 7 : small)
    show("text, Character", first ? "l" : Character("q"))
    let equal: any Equatable = first ? 1 : number
    show("Equatable", equal)
    let shown: any CustomStringConvertible = first ? "l" : part
    show("CustomStringConvertible", shown)
    show("returned", result(first, maybe))
}

func result(_ first: Bool, _ maybe: Double?) -> Any { first ? 1 : maybe }

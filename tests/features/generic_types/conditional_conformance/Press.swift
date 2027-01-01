struct Stamp: Printable {
    var country: String
    var value: Double

    func printed() -> String {
        return "\(country) \(value)"
    }
}

func run<P: Printable>(_ value: P, copies: Int) -> String {
    var text = ""
    for _ in 0..<copies {
        text += value.printed() + ";"
    }
    return text
}

func sheet(_ stamps: [Stamp]) -> Wrapper<[Stamp]> {
    return Wrapper(mark: -8, item: stamps)
}

func erased(_ value: Any) -> String {
    guard let printable = value as? any Printable else {
        return "not printable"
    }
    return printable.printed()
}

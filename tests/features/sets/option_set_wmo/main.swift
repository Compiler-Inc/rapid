struct Mode: OptionSet {
    let rawValue: Int
    static let defaultMode: Mode = []
    static let temp = Mode(rawValue: 1)
}

func insertThroughAlgebra<S: SetAlgebra>(_ set: inout S, _ member: S.Element) -> (Bool, S.Element) {
    return set.insert(member)
}

var m: Mode = .defaultMode
let r1 = insertThroughAlgebra(&m, .temp)
let r2 = insertThroughAlgebra(&m, .temp)
print(r1.0, r1.1.rawValue, r2.0, r2.1.rawValue, m.rawValue, m.contains(.temp))

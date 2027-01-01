// One type for several functions: a name of a function is @Sendable in mode 6 and not in mode 5, a value that is stored as a
// plain function is not, and a closure is it only where that is asked for.
func same(_ x: Int) -> Int { x }

func pair<T>(_ first: T, _ second: T) -> String { "\(T.self)" }

struct Two {
    static func text(_ x: Int) -> String { "t\(x)" }
}

func joinedNames() -> [String] {
    let plain: (Int) -> Int = { $0 }
    return [
        pair(same, same),
        pair(plain, same),
        pair(same, plain),
        pair(same, { (x: Int) -> Int in x }),
        pair(plain, plain),
    ]
}

func mapped() -> String {
    [1, 2].map(Two.text).joined() + "\([3, 4].map(same))" + "\(Optional(5).map(same)!)"
}

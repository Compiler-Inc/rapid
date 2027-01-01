struct Token: ~Copyable {
    var code: Int
    init(_ code: Int) { self.code = code }
}

struct Tag<T: ~Copyable>: ~Copyable {
    var value: Int
    init(_ value: Int) { self.value = value }
}
extension Tag: Copyable where T: Copyable {}

func makeTag<T: ~Copyable>(_ value: Int, _ type: T.Type) -> Tag<T> {
    Tag<T>(value)
}

func copyPair(_ t: Tag<Int>) -> (Int, Int) {
    let a = t
    let b = t
    return (a.value, b.value)
}

func runCases() -> String {
    let direct = Tag<Int>(99)
    let pair = copyPair(direct)
    let noncopy = Tag<Token>(7)
    let made = makeTag(12, Int.self)
    return "\(direct.value),\(pair.0),\(pair.1),\(noncopy.value),\(made.value)"
}

struct Pair<A, B> {
    var a: A
    var b: B
}

extension Pair where A == Int, B == Int {
    static func zero() -> Pair { return Pair(a: 0, b: 1) }
    static func count() -> Int { return 7 }
    func sum() -> Int { return a + b }
}

extension Pair where A == Int {
    func first() -> Int { return a }
}

struct Pair<A, B> {
    var a: A
    var b: B
    var n: Int
}

extension Pair: Equatable where A: Equatable, B: Equatable {}

struct Lead<A, B> {
    var a: A
    var n: Int
}

extension Lead: Equatable where A: Equatable {}

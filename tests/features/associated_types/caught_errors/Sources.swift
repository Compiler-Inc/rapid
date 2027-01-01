struct Bad: Error, Equatable { let n: Int; let why: String }
enum Dry: Error { case dry(Int), sealed }

protocol Source {
    associatedtype Failure: Error
    associatedtype Output
    func pull() throws(Failure) -> Output
}

/// Throws without a type: the associated type is a box.
struct Loose: Source {
    var n: Int
    func pull() throws -> Int {
        if n > 2 { throw Bad(n: n, why: "loose") }
        return n
    }
}
struct Wide: Source {
    var n: Int
    func pull() throws -> String {
        if n > 2 { throw Dry.dry(n) }
        return "wide \(n)"
    }
}
struct Strict: Source {
    var n: Int
    func pull() throws(Bad) -> [Int] {
        if n > 2 { throw Bad(n: n, why: "strict") }
        return [n, n]
    }
}
struct Quiet: Source {
    var n: Int
    func pull() -> Int { n * 10 }
}

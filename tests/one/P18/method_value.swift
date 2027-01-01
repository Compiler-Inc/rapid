class K {
    func c(_ x: Int) -> Int { x }
    func t(_ x: K) throws -> K { x }
    static func s(_ x: Int) -> Int { x }
}
struct V { var v: Int; func c(_ x: Int) -> Int { x } }
struct Gen<T> { var t: T; func c(_ x: T) -> T { x } }
protocol Pr { func c(_ x: Int) -> Int }

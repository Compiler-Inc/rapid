class Base<T> {
    func o(_ x: T) -> T { x }
    func p() -> Base<T> { self }
    func q(_ x: Base<T>) -> Int? { 1 }
    func r() throws -> T { fatalError() }
}
class Der: Base<Int> {
    override func o(_ x: Int) -> Int { x }
    override func p() -> Der { self }
    override func q(_ x: Base<Int>) -> Int { 1 }
    override func r() -> Int { 1 }
}
class Mid<U>: Base<(U, Int)> {
    override func o(_ x: (U, Int)) -> (U, Int) { x }
}

protocol Shown {}
extension Int: Shown {}

struct Row<T> { var t: T }
extension Row: Shown where T: Shown {}

struct Frame<X: Shown> {
    var x: X
    init(_ x: X) { self.x = x }
}

struct Rows<A: Sequence, B> where A.Element == Row<B>, B: Shown {
    var a: A
    init(_ a: A) { self.a = a }
}

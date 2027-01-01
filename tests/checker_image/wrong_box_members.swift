struct Box<T> { var t: T }
protocol Sub {
    associatedtype A
    var a: A { get set }
    var takes: (A) -> Void { get }
    func take(_ x: A)
    func same(_ x: Self) -> Bool
    func list(_ x: [A])
    func out(_ x: inout A)
    func box() -> Box<A>
    subscript(_ x: A) -> Int { get }
}
extension Sub { func helper(_ x: A) -> Int { 1 } }
func use(_ s: any Sub, _ x: Any, _ c: any Collection) {
    s.take(x)
    _ = s.takes
    _ = s.same(s)
    s.list([])
    var y = x
    s.out(&y)
    _ = s.box()
    _ = s[x]
    _ = s.helper(x)
    var t = s
    t.a = x
    _ = c[c.startIndex]
    _ = c.enumerated()
}

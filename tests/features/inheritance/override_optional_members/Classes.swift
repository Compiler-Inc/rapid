open class A { public init() {}
    open subscript(_ i: Int) -> Int { get { i } set { print("A set", i, newValue) } }
    open subscript(ro i: Int) -> Int { i }
    open class func make(_ x: Int) -> Int { x }
    open func own(_ x: consuming String) -> Int { x.count }
    open func io(_ x: Int, _ y: inout Int) { y += x }
    open func gen<U>(_ u: U, _ n: Int) -> String { "\(u) \(n)" }
    open func vari(_ n: Int, _ x: Int...) -> Int { x.count + n } }
open class B: A {
    open override subscript(ro i: Int?) -> Int { (i ?? 100) + 1 }
    open override class func make(_ x: Int?) -> Int { (x ?? 100) + 1 }
    open override func own(_ x: consuming String?) -> Int { 10 + (x?.count ?? 0) }
    open override func io(_ x: Int?, _ y: inout Int) { y += 100 + (x ?? 0) }
    open override func gen<U>(_ u: U?, _ n: Int?) -> String { "B \(u!) \(n!)" }
    open override func vari(_ n: Int?, _ x: Int...) -> Int { x.count + 100 + (n ?? 0) } }
public func use(_ a: A, _ t: A.Type) { print(a[1], a[ro: 2]); a[2] = 3; a[4] += 1; var y = 1; a.io(2, &y); print(y, t.make(3), a.own("a string that lies on the heap for sure"), a.gen("g", 5), a.gen(7, 6), a.vari(1, 2, 3)) }

func n() -> Int { n() }
class A { func p(_ x: Int) {}; func q(_ x: (Int, Int)) {}; func o() -> (Int, Int)? { o() }; init(_ x: Int) {} }
class C: A {
    override func p(_ x: Int?) {}
    override func q(_ x: (Int, Int)?) {}
    override func o() -> (Int, Int) { (n(), n()) }
    override init(_ x: Int?) { super.init(n()) }
}

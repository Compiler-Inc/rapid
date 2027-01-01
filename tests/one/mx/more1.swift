@freestanding(expression) macro str<T>(_ v: T) -> (T, String) = #externalMacro(module: "Demo", type: "Str")
@freestanding(expression) macro uniq(_ v: Int) -> Int = #externalMacro(module: "Demo", type: "Uniq")
@freestanding(expression) macro loc() -> (String, Int, Int, String, String, Int) = #externalMacro(module: "Demo", type: "Loc")
@freestanding(declaration, names: arbitrary) macro fn(_ s: String) = #externalMacro(module: "Demo", type: "Fn")
@attached(peer, names: suffixed(Twice)) macro Peer() = #externalMacro(module: "Demo", type: "Peer")
@attached(member, names: named(made), named(init), named(Keys)) macro Mem() = #externalMacro(module: "Demo", type: "Mem")
@attached(body) macro Bod() = #externalMacro(module: "Demo", type: "Bod")
let top = #uniq(1)
var computed: Int { #uniq(2) }
extension Array where Element == Int {
    func ext<T>(_ x: T, label y: Int) -> Int { #uniq(3) + #uniq(4) }
    @Peer func p() -> Int { 1 }
}
struct Gen<X, Y: Equatable> {
    var stored: Int = #uniq(5)
    init(q: Int) { stored = #uniq(q) }
    subscript(i: Int) -> Int { get { #uniq(6) } set { _ = #uniq(7) } }
    enum In { static func deep() { let c = { (a: Int) -> Int in #uniq(a) }; _ = c(1); func local() { _ = #uniq(8) }; local() } }
    #fn("one")
    @Mem struct B { var a: Int }
}
/// a comment
@Peer
private func commented() -> Int { /* in */ 1 } // after
@Bod func lots(_ a: Int, b c: String = "x\"y\\") throws -> Int { a }
class C { deinit { _ = #uniq(9) }; class func k() -> Int { #uniq(10) }; @Peer static func st() -> Int { 2 } }
if #uniq(11) > 0 { print(#str("é")) }
#if DEBUG
print(#uniq(12))
#else
print(#uniq(13))
#endif
_ = #loc

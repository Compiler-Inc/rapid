// Records of `some` results: which context they have, what is promised, what is behind them.
// The test does not check bodies: a comment says what is behind the results in its line.
public protocol P { func p() -> Int }
public protocol Q<E>: P { associatedtype E; func e() -> E }
protocol C: AnyObject { func c() }
public struct S: P { public init() {}; public func p() -> Int { 1 } }
public struct G<T>: Q { var t: T; public func p() -> Int { 2 }; public func e() -> T { t } }
struct W<T: P>: P { var t: T; func p() -> Int { t.p() } }
extension Int: P { public func p() -> Int { self } }
struct L<T> { var t: T }
extension L: P where T: P { func p() -> Int { t.p() } }
final class K: C, P { func c() {}; func p() -> Int { 3 } }

public func open() -> some P { S() }                                    // = M.S
func plain() -> some P { S() }                                          // = M.S
private func hidden() -> some P { S() }                                 // = M.S
func generic<T>(_ t: T) -> some Q<T> { G(t: t) }                        // = M.G<$0_0>
func bounded<T: P>(_ t: T) -> some P { W(t: t) }                        // = M.W<$0_0>
func itself<T: P>(_ t: T) -> some P { t }                               // = $0_0
func conditional<T: P>(_ t: T) -> some P { L(t: t) }                    // = M.L<$0_0>
func closed() -> some P { L(t: S()) }                                   // = M.L<M.S>
func both() -> some P & Hashable { 4 }                                 // = Swift.Int
func two() -> (some P, some Hashable) { (S(), 1) }                      // = M.S, Swift.Int
func cls() -> some C { K() }                                            // = M.K
func clsBoth() -> some C & P { K() }                                    // = M.K
func anything() -> some Any { S() }                                     // = M.S
func sendable() -> some Sendable { 1 }                                  // = Swift.Int
func nested() -> some P { plain() }                                     // = @opaque(M.plain(), 0)
func around() -> some P { W(t: plain()) }                               // = M.W<@opaque(M.plain(), 0)>
func reaches<T: Q>(_ t: T) -> some P where T.E: P { t.e() }             // = $0_0.[M.Q]E
func twice<T: Q, U: Q>(_ t: T, _ u: U) -> (some Q<T.E>, some Q<U.E>) where T.E: P { (t, u) }     // = $0_0, $0_1
func equal<T: Q>(_ t: T) -> (some Q<T.E>, some Q<T.E>) where T.E: P { (t, t) }                   // = $0_0, $0_0
func before<T: Q, U: Q>(_ t: T, _ u: U) -> some Q<T.E> where U.E: P { t }                        // = $0_0
func chain<T: Q, U: Q>(_ t: T, _ u: U) -> some Q<T.E> where T.E == U.E { t }                     // = $0_0
func base<T: Base & P>(_ t: T) -> some Base & P { t }                   // = $0_0
func object<T: AnyObject>(_ t: T) -> some AnyObject { t }               // = $0_0
func unique(_ t: consuming some ~Copyable) -> some ~Copyable { t }      // = $0_0
func packed<each T: P>(_ t: repeat each T) -> some Any { 1 }            // = Swift.Int
var global: some P { S() }                                              // = M.S

struct Holder<T: P> {
    var t: T
    func method() -> some P { t }                                       // = $0_0
    var prop: some P { W(t: t) }                                        // = M.W<$0_0>
    static func st() -> some P { S() }                                  // = M.S
    subscript(i: Int) -> some P { S() }                                 // = M.S
    func gen<U: P>(_ u: U) -> some P { W(t: u) }                        // = M.W<$1_0>
    private func priv() -> some P { t }                                 // = $0_0
}
extension Holder {
    func more() -> some P { t }                                         // = $0_0
}
extension Holder where T == S {
    func onlyS() -> some P { t }                                        // = M.S
}
extension Holder where T: Q {
    func onlyQ() -> some Q<T.E> { t }                                   // = $0_0
}
struct Plain {
    func inside() -> some P { S() }                                     // = M.S
    func gen<U: P>(_ u: U) -> some P { u }                              // = $0_0
}
extension Int {
    func inInt() -> some P { S() }                                      // = M.S
}
extension Array {
    func inArray() -> some P { S() }                                    // = M.S
}
extension P {
    func inP() -> some P { W(t: self) }                                 // = M.W<$0_0>
    var asVar: some P { self }                                          // = $0_0
}
class Base {
    func m() -> some P { S() }                                          // = M.S
}

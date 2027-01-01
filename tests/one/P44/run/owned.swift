public final class C { let n: Int; init(_ n: Int) { self.n = n; alive += 1 }; deinit { alive -= 1 } }
extension C: CustomStringConvertible { public var description: String { "C(\(n))" } }
public struct Row<each T> {
    var count: Int
    @inline(never) public init(_ t: repeat each T) { note("row", repeat each t); count = 0; for _ in repeat each t { count += 1 } }
}
struct Stop: Error {}
@inline(never) public func take<each T>(_ t: repeat each T) { note("take", repeat each t) }
@inline(never) public func check<T>(_ t: T) throws -> T { if "\(t)" == "stop" { throw Stop() }; return t }
@inline(never) public func types<each T>(_ t: repeat (each T).Type) { note("types", repeat each t) }

@_silgen_name("$s1M5threeyAA3RowVySi_SSAA1CCQPGSi_SSAFtF") func three_(_ n: Int, _ s: String, _ c: C) -> Row<Int, String, C>
@_silgen_name("$s1M4passyAA3RowVyxxQp_QPGxxQpRvzlF") func pass_<each T>(_ t: repeat each T) -> Row<repeat each T>
@_silgen_name("$s1M7checkedyyxxQpKRvzlF") func checked_<each T>(_ t: repeat each T) throws
@_silgen_name("$s1M7typesOfyyxxQpRvzlF") func typesOf_<each T>(_ t: repeat each T)
@_silgen_name("$s1M9makeTupleyyxxQpRvzlF") func makeTuple_<each T>(_ t: repeat each T)
@_silgen_name("$s1M7consumeyyxxQp_tn_tRvzlF") func consume_<each T>(_ t: consuming (repeat each T))

@main enum Program {
    static func main() {
        let small = Three(a: 1, b: 2, c: 3), long = String(repeating: "long ", count: 6)
        leaves("three") {
            precondition(three_(1, long, C(2)).count == 3)
            expect("three", "row Int:1 String:\(long) C:C(2)")
        }
        leaves("pass") {
            precondition(pass_().count == 0 && pass_(small, C(1), long).count == 3)
            expect("pass", "row", "row Three:1.2.3 C:C(1) String:\(long)")
        }
        leaves("checked") {
            try! checked_(small, C(1), long)
            expect("checked", "take Three:1.2.3 C:C(1) String:\(long)")
            do { try checked_(C(1), small, C(2), "stop", C(3)); fatalError("nothing was thrown") } catch { precondition(error is Stop) }
            do { try checked_("stop"); fatalError("nothing was thrown") } catch { precondition(error is Stop) }
            expect("checked")
        }
        leaves("typesOf") {
            typesOf_(1, C(1), small)
            expect("typesOf", "types Int.Type:Int C.Type:C Three.Type:Three")
        }
        leaves("makeTuple") {
            makeTuple_()
            makeTuple_(C(1))
            makeTuple_(small, C(1), long)
            expect("makeTuple", "take", "take C:C(1)", "take Three:1.2.3 C:C(1) String:\(long)")
        }
        leaves("consume") {
            consume_((small, C(1), long))
            expect("consume", "take Three:1.2.3 C:C(1) String:\(long)")
        }
        print("P44 owned: passed")
    }
}

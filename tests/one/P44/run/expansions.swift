public protocol P { func go() -> Int }
public struct Row<T> { var value: T; @inline(never) public init(_ value: T) { self.value = value } }
public struct Wrap<T>: CustomStringConvertible {
    var t: T
    @inline(never) public init(_ t: T) { self.t = t }
    public var description: String { "Wrap(\(t))" }
}
@inline(never) public func take<each T>(_ t: repeat each T) { note("take", repeat each t) }
@inline(never) public func give<each T>(_ t: repeat each T) -> (repeat each T) { note("give", repeat each t); return (repeat each t) }

// Ours.
@_silgen_name("$s1M7makeRowyAA0B0VyxxQp_tGxxQpRvzlF") func makeRow_<each C>(_ c: repeat each C) -> Row<(repeat each C)>
@_silgen_name("$s1M7forwardyyxxQpRvzlF") func forward_<each T>(_ t: repeat each T)
@_silgen_name("$s1M5mixedyyxxQpRvzlF") func mixed_<each T>(_ t: repeat each T)
@_silgen_name("$s1M7wrappedyyxxQpRvzlF") func wrapped_<each T>(_ t: repeat each T)
@_silgen_name("$s1M5goAllyyxxQpRvzAA1PRzlF") func goAll_<each T: P>(_ t: repeat each T)
@_silgen_name("$s1M5tupleySi_xxQptSi_xxQptRvzlF") func tuple_<each T>(_ n: Int, _ t: repeat each T) -> (Int, repeat each T)
@_silgen_name("$s1M7ofTupleyyxxQp_t_tRvzlF") func ofTuple_<each T>(_ t: (repeat each T))
@_silgen_name("$s1M6resultyxxQp_txxQpRvzlF") func result_<each T>(_ t: repeat each T) -> (repeat each T)
@_silgen_name("$s1M5knownySi_SStSi_SStF") func known_(_ n: Int, _ s: String) -> (Int, String)

struct A: P { var n: Int; func go() -> Int { log.append("A\(n)"); return n } }
struct B: P { var s: String; func go() -> Int { log.append("B\(s)"); return 0 } }
struct Generic<T>: P { var t: T; func go() -> Int { log.append("G\(t)"); return 0 } }

let long = String(repeating: "long ", count: 6)
let three = Three(a: 1, b: 2, c: 3)

@main enum Program {
    static func main() {
        leaves("forward") {
            forward_()
            forward_(1)
            forward_(three, long, 2.5, Counted(4))
            expect("forward", "take", "take Int:1", "take Three:1.2.3 String:\(long) Double:2.5 Counted:Counted(4)")
        }
        leaves("mixed") {
            mixed_()
            mixed_(three, Counted(1))
            expect("mixed", "take Int.Type:Int", "take Three:1.2.3 Counted:Counted(1) Int.Type:Int")
        }
        leaves("wrapped") {
            wrapped_()
            wrapped_(long)
            wrapped_(three, Counted(1), 7)
            expect("wrapped", "take", "take Wrap<String>:Wrap(\(long))",
                   "take Wrap<Three>:Wrap(1.2.3) Wrap<Counted>:Wrap(Counted(1)) Wrap<Int>:Wrap(7)")
        }
        leaves("goAll") {
            goAll_()
            goAll_(A(n: 1), B(s: long), Generic(t: Counted(3)), Generic(t: three))
            expect("goAll", "A1", "B\(long)", "GCounted(3)", "G1.2.3")
        }
        leaves("makeRow") {
            let one = makeRow_(Counted(1)), none = makeRow_(), many = makeRow_(three, Counted(2), UInt8(9), long)
            note("rows", one.value, none.value, many.value.0, many.value.1, many.value.2, many.value.3)
            expect("makeRow", "rows Counted:Counted(1) ():() Three:1.2.3 Counted:Counted(2) UInt8:9 String:\(long)")
        }
        leaves("tuple") {
            let none = tuple_(5), some = tuple_(6, three, Counted(1), long)
            note("tuple", none, some.0, some.1, some.2, some.3)
            expect("tuple", "tuple Int:5 Int:6 Three:1.2.3 Counted:Counted(1) String:\(long)")
        }
        leaves("ofTuple") {
            ofTuple_(())
            ofTuple_((1, three, Counted(1)))
            expect("ofTuple", "take", "take Int:1 Three:1.2.3 Counted:Counted(1)")
        }
        leaves("result") {
            result_()
            let r = result_(Counted(1), three, long)
            note("result", r.0, r.1, r.2)
            let line = "Counted:Counted(1) Three:1.2.3 String:\(long)"
            expect("result", "give", "give \(line)", "result \(line)")
        }
        let k = known_(3, long)
        note("known", k.0, k.1)
        expect("known", "give Int:3 String:\(long)", "known Int:3 String:\(long)")
        print("P44 expansions: passed")
    }
}

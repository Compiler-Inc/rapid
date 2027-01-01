public struct Wrap<T>: CustomStringConvertible {
    var t: T
    @inline(never) public init(_ t: T) { self.t = t }
    public var description: String { "Wrap(\(t))" }
}
public struct Holder<each T>: CustomStringConvertible {
    var all: (repeat each T)
    @inline(never) public init(_ t: repeat each T) { all = (repeat each t) }
    @inline(never) public func count() -> Int { var n = 0; for _ in repeat each all { n += 1 }; return n }
    @_silgen_name("$s1M6HolderV4showyyF") func show_()
    public var description: String { var s = "<"; for x in repeat each all { s += "\(x);" }; return s + ">" }
}
@inline(never) public func take<each T>(_ t: repeat each T) { note("take", repeat each t) }

@_silgen_name("$s1M5buildyAA6HolderVyxxQp_QPGxxQpRvzlF") func build_<each T>(_ t: repeat each T) -> Holder<repeat each T>
@_silgen_name("$s1M8buildOneyAA6HolderVySi_SSQPGSi_SStF") func buildOne_(_ n: Int, _ s: String) -> Holder<Int, String>
@_silgen_name("$s1M4fillyAA6HolderVyAA4WrapVyxGxQp_QPGxxQpRvzlF") func fill_<each T>(_ t: repeat each T) -> Holder<repeat Wrap<each T>>
@_silgen_name("$s1M4openyyAA6HolderVyxxQp_QPGRvzlF") func open_<each T>(_ h: Holder<repeat each T>)
@_silgen_name("$s1M4sizeySiAA6HolderVyxxQp_QPGRvzlF") func size_<each T>(_ h: Holder<repeat each T>) -> Int
@_silgen_name("$s1M6nestedyyxxQpRvzlF") func nested_<each T>(_ t: repeat each T)
@_silgen_name("$s1M7wrapAllyAA4WrapVyxGxQp_txxQpRvzlF") func wrapAll_<each T>(_ t: repeat each T) -> (repeat Wrap<each T>)

@main enum Program {
    static func main() {
        let small = Three(a: 1, b: 2, c: 3), long = String(repeating: "long ", count: 6)
        leaves("build") {
            note("built", build_(), build_(Counted(1)), build_(small, Counted(2), long), buildOne_(3, long))
            expect("build", "built Holder<Pack{}>:<> Holder<Pack{Counted}>:<Counted(1);> " +
                   "Holder<Pack{Three, Counted, String}>:<1.2.3;Counted(2);\(long);> Holder<Pack{Int, String}>:<3;\(long);>")
        }
        leaves("fill") {
            note("filled", fill_(), fill_(small, Counted(1), long))
            expect("fill", "filled Holder<Pack{}>:<> " +
                   "Holder<Pack{Wrap<Three>, Wrap<Counted>, Wrap<String>}>:<Wrap(1.2.3);Wrap(Counted(1));Wrap(\(long));>")
        }
        leaves("open") {
            open_(Holder())
            open_(Holder(small))
            open_(Holder(small, Counted(1), long))
            Holder(UInt8(7), long, Counted(2)).show_()
            expect("open", "take", "take Three:1.2.3", "take Three:1.2.3 Counted:Counted(1) String:\(long)",
                   "take UInt8:7 String:\(long) Counted:Counted(2)")
        }
        leaves("size") { precondition(size_(Holder()) == 0 && size_(Holder(small, Counted(1), long)) == 3) }
        leaves("nested") {
            nested_(small, Counted(1))
            expect("nested", "take Holder<Pack{Three, Counted}>:<1.2.3;Counted(1);> Int.Type:Int")
        }
        leaves("wrapAll") {
            let all = wrapAll_(small, Counted(1), long)
            note("wrapped", all.0, all.1, all.2)
            expect("wrapAll", "wrapped Wrap<Three>:Wrap(1.2.3) Wrap<Counted>:Wrap(Counted(1)) Wrap<String>:Wrap(\(long))")
        }
        print("P44 holders: passed")
    }
}

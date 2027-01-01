@inline(never) public func use<T>(_ t: T) -> Bool { note("use", t); return "\(t)" == "stop" }
@inline(never) public func make<T>(_ t: T) -> T { note("make", t); return t }

@_silgen_name("$s1M5plainyyxxQpRvzlF") func plain_<each T>(_ t: repeat each T)
@_silgen_name("$s1M4madeyyxxQpRvzlF") func made_<each T>(_ t: repeat each T)
@_silgen_name("$s1M6leaves_1nSixxQp_SitRvzlF") func leaves_<each T>(_ t: repeat each T, n: Int) -> Int

@main enum Program {
    static func main() {
        let three = Three(a: 1, b: 2, c: 3)
        leaves("plain") {
            plain_()
            plain_(three, Counted(1), "s")
            expect("plain", "use Three:1.2.3", "use Counted:Counted(1)", "use String:s")
        }
        leaves("made") {
            made_(three, Counted(1), "s")
            expect("made", "make Three:1.2.3", "make Counted:Counted(1)", "make String:s")
        }
        leaves("leaves") {
            precondition(leaves_(Counted(1), "stop", Counted(2), n: 41) == 41)
            expect("leaves", "use Counted:Counted(1)", "use String:stop")
            precondition(leaves_(Counted(1), n: 42) == 42)
            expect("leaves", "use Counted:Counted(1)")
        }
        print("P44 loops: passed")
    }
}

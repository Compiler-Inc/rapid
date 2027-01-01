// The stock side of values.tt: calls every function there with values that are counted, and looks at the results.
import Foundation

@_silgen_name("$s1M6numberSiyF") func number() -> Int
@_silgen_name("$s1M8negatives4Int8VyF") func negative() -> Int8
@_silgen_name("$s1M5larges6UInt64VyF") func large() -> UInt64
@_silgen_name("$s1M8fractionSdyF") func fraction() -> Double
@_silgen_name("$s1M4halfSfyF") func half() -> Float
@_silgen_name("$s1M3yesSbyF") func yes() -> Bool
@_silgen_name("$s1M4textSSyF") func text() -> String
@_silgen_name("$s1M6letterSJyF") func letter() -> Character
@_silgen_name("$s1M4wrapyxSgxlF") func wrap<T>(_ t: T) -> T?
@_silgen_name("$s1M4noneyxSgxlF") func none<T>(_ t: T) -> T?
@_silgen_name("$s1M5forceyxxSglF") func force<T>(_ t: T?) -> T
@_silgen_name("$s1M8forceIntyS2iSgF") func forceInt(_ n: Int?) -> Int
@_silgen_name("$s1M4pairyx_Sitx_SitlF") func pair<T>(_ t: T, _ n: Int) -> (T, Int)
@_silgen_name("$s1M5firstyxx_Sit_tlF") func first<T>(_ t: (T, Int)) -> T
@_silgen_name("$s1M5arrayySayxGx_xtlF") func array<T>(_ a: T, _ b: T) -> [T]
@_silgen_name("$s1M5emptySaySiGyF") func empty() -> [Int]
@_silgen_name("$s1M3setyShySSGSSF") func set(_ a: String) -> Set<String>
@_silgen_name("$s1M10dictionaryySDySSSiGSS_SitF") func dictionary(_ a: String, _ n: Int) -> [String: Int]
@_silgen_name("$s1M3anyyypxlF") func any<T>(_ t: T) -> Any
@_silgen_name("$s1M6anyIntyypSiF") func anyInt(_ n: Int) -> Any
@_silgen_name("$s1M5isIntySbypF") func isInt(_ x: Any) -> Bool
@_silgen_name("$s1M4castyxSgyplF") func cast<T>(_ x: Any) -> T?
@_silgen_name("$s1M9castForceyxyplF") func castForce<T>(_ x: Any) -> T
@_silgen_name("$s1M9castInneryxSgypSglF") func castInner<T>(_ x: Any?) -> T?
@_silgen_name("$s1M9castErroryxSgs0B0_plF") func castError<T>(_ x: any Error) -> T?
@_silgen_name("$s1M8castIntsySaySiGSgSayypGF") func castInts(_ x: [Any]) -> [Int]?
@_silgen_name("$s1M6isIntsySbSayypGF") func isInts(_ x: [Any]) -> Bool
@_silgen_name("$s1M9hashablesyShys11AnyHashableVGShySSGF") func hashables(_ s: Set<String>) -> Set<AnyHashable>
@_silgen_name("$s1M8hashableys11AnyHashableVxSHRzlF") func hashable<T: Hashable>(_ t: T) -> AnyHashable
@_silgen_name("$s1M6typeOfyypXpypF") func typeOf(_ x: Any) -> Any.Type
@_silgen_name("$s1M10errorAsAnyyyps5Error_pF") func errorAsAny(_ x: any Error) -> Any
@_silgen_name("$s1M3boxys5Error_pxsACRzlF") func box<T: Error>(_ t: T) -> any Error
@_silgen_name("$s1M4toCGy12CoreGraphics7CGFloatVSdF") func toCG(_ d: Double) -> CGFloat
@_silgen_name("$s1M6fromCGySd12CoreGraphics7CGFloatVF") func fromCG(_ c: CGFloat) -> Double
@_silgen_name("$s1M9erasePairyyp_SiSgtSi_SSt_tF") func erasePair(_ t: (Int, String)) -> (Any, Int?)

nonisolated(unsafe) var live = 0
nonisolated(unsafe) var failures = 0
final class Token: Hashable {
    let n: Int
    init(_ n: Int) { self.n = n; live += 1 }
    deinit { live -= 1 }
    static func == (a: Token, b: Token) -> Bool { a.n == b.n }
    func hash(into h: inout Hasher) { h.combine(n) }
}
struct Pair: Equatable { var a: Token, b: Int16 }
struct Bad: Error, Equatable { var t: Token }

func check(_ what: String, _ ok: Bool) {
    if !ok { failures += 1; print("wrong: \(what)") }
}
func balanced(_ what: String, _ body: () -> Void) {
    let before = live
    body()
    check("\(what): \(live - before) objects left", live == before)
}

check("number", number() == 42)
check("negative", negative() == -128)
check("large", large() == .max)
check("fraction", fraction() == 1.1)
check("half", half() == -12)
check("yes", yes())
check("text", text() == "grüß dich, Welt" && text().utf8.count == 17)
check("letter", letter() == "é")
check("empty", empty().isEmpty)
check("set", set("a rather long string of text") == ["a rather long string of text"])
check("dictionary", dictionary("key", 7) == ["key": 7])
check("CGFloat", toCG(2.5) == 2.5 && fromCG(-0.25) == -0.25)
check("force", forceInt(9) == 9)
check("anyInt", anyInt(5) as? Int == 5)
check("isInt", isInt(5) && !isInt("5") && !isInt(5.0))
check("castInts", castInts([1, 2]) == [1, 2] && castInts([1, "2"]) == nil)
check("isInts", isInts([1, 2]) && !isInts(["1"]))
check("hashables", hashables(["a", "b"]) == [AnyHashable("a"), AnyHashable("b")])
check("typeOf", typeOf(5) == Int.self && typeOf(Pair(a: Token(1), b: 2)) == Pair.self)
let erased = erasePair((4, "a rather long string of text"))
check("erasePair", erased.0 as? String == "a rather long string of text" && erased.1 == 4)

balanced("Optional") {
    check("wrap", wrap(Pair(a: Token(1), b: 2)) == Pair(a: Token(1), b: 2) && wrap("s") == "s" && wrap(Token(3))?.n == 3)
    check("none", none(Token(1)) == nil && none(5) == nil)
    check("force", force(Pair(a: Token(4), b: 5)).a.n == 4 && force(6) == 6)
}
balanced("tuple") {
    let made = pair(Pair(a: Token(1), b: 2), 3)
    check("pair", made.0.a.n == 1 && made.1 == 3)
    check("first", first(made) == made.0 && first((Token(8), 1)).n == 8)
}
balanced("array") {
    check("array", array(Token(1), Token(2)).map(\.n) == [1, 2] && array("a", "b") == ["a", "b"])
    check("array of pairs", array(Pair(a: Token(1), b: 2), Pair(a: Token(3), b: 4)).map(\.a.n) == [1, 3])
}
balanced("existential") {
    check("any", any(Token(5)) as? Token == Token(5) && any(Pair(a: Token(6), b: 1)) as? Pair == Pair(a: Token(6), b: 1))
    check("hashable", hashable(Token(7)) == AnyHashable(Token(7)) && hashable(8) == AnyHashable(8))
    check("box", box(Bad(t: Token(9))) as? Bad == Bad(t: Token(9)))
    check("errorAsAny", errorAsAny(Bad(t: Token(9))) as? Bad == Bad(t: Token(9)))
}
balanced("cast") {
    check("cast", cast(Token(1)) == Token(1) && (cast(Token(1)) as String?) == nil && cast(4) == 4)
    check("castForce", castForce(Pair(a: Token(2), b: 3)) == Pair(a: Token(2), b: 3) && castForce(3) == 3)
    check("castInner", castInner(Token(3)) == Token(3) && (castInner(nil) as Token?) == nil && (castInner("a") as Token?) == nil)
    check("castError", castError(Bad(t: Token(4))) == Bad(t: Token(4)) && (castError(Bad(t: Token(4))) as Token?) == nil)
}
print(failures == 0 ? "values: right" : "values: \(failures) wrong")
exit(failures == 0 ? 0 : 1)

// One item after each line with a name; each goes into a file of its own. Compiled by both.
// ---- fixedArities
@Fixed func fixed0() -> String { }
@Fixed func fixed1(_ n: Int) -> String { n }
@Fixed func fixed2(_ n: Int) -> String { n; "b" }
@Fixed func fixed2Other(_ n: Int) -> String { "b"; n + 1 }
@Fixed func fixed3<T>(_ t: T) -> String { 1; t; 2.5 }
// ---- variadic
@Sum func variadic(_ n: Int) -> Int { n; n * 2; 3; -n; n > 1 ? 7 : 8 }
// ---- packs
@Tree func packs(_ n: Int8) -> Many<Int, Double, String, [Int], (Int, Bool), Int8> { 1; 2.5; "x"; [1, 2]; (3, true); n }
// ---- packGeneric
@Tree func packGeneric<A, B>(_ a: A, _ b: B) -> Many<A, B, [A], (B, A)> { a; b; [a, a]; (b, a) }
// ---- partial
@Steps func partial(_ n: Int) -> Many<Many<Many<Int, String>, Double>, [Int]> { n; "s"; 1.5; [n] }
// ---- partialOne
@Steps func partialOne(_ s: String) -> String { s + "!" }
// ---- partialBranches
@Steps func partialBranches(_ n: Int) -> Many<Either<Int, String>?, Int> { if n > 0 { if n == 1 { n } else { "many" } }; 9 }
// ---- partialJoined
@Joined func partialJoined(_ n: Int8) -> String { "a"; n; 12; for i in 0..<3 { i; "b" } }
// ---- finalByResult
@Joined func finalByResult(_ n: Int) -> Int { "abc"; n }
// ---- expressions
@Lines func expressions(_ n: Int) -> [String] { n; "text"; ["a", "b"]; say("called"); (); say(5) }
// ---- literals
@Numbers func literals() -> [String] { 1; -2; 2.5; "c"; true; nil; [1, 2]; [:]; ["k": 1]; 0x10; 1e3 }
// ---- literalsSmall
@Small func literalsSmall(_ n: Int8) -> [String] { 1; -2; "c"; n + 1; 3 * 4 }
// ---- literalsAlone
@Tree func literalsAlone() -> Many<Int, Double, String, Bool, Int?, [String: [Double]], Float> { 1; 1.0; "\(1)s"; false; nil as Int?; ["a": [1, 2.5]]; 3 as Float }
// ---- optional
@Lines func optional(_ n: Int) -> [String] { if n > 1 { "big"; n }; if n == 0 { "zero" } else if n == 1 { "one" } }
// ---- optionalTyped
@Tree func optionalTyped(_ n: Int) -> Many<Int?, Many<String, Int>?> { if n > 0 { n }; if n > 1 { "a"; n } }
// ---- olderIf
@Older func olderIf(_ n: Int) -> Int { if n > 0 { n; 10 }; 100; if n > 1 { if n > 2 { 1000 } } }
// ---- bindings
@Lines func bindings(_ o: Int?, _ s: Shape) -> [String] {
    if let o { o }
    if let k = o, k > 1, case .line(let w) = s { k; w }
    if case .box(let w, h: 2) = s { "box"; w } else if let o { "else \(o)" }
}
// ---- either
@Lines func either(_ n: Int) -> [String] { if n == 0 { "zero" } else { "other"; n } }
// ---- eitherTyped
@Tree func eitherTyped(_ n: Int) -> Either<Int, Many<String, Double>> { if n == 0 { n } else { "two"; 2.0 } }
// ---- chain3
@Tree func chain3(_ n: Int) -> Either<Either<Int, String>, Double> { if n == 0 { 0 } else if n == 1 { "1" } else { 2.0 } }
// ---- chain4
@Tree func chain4(_ n: Int) -> Either<Either<Int, String>, Either<Double, [Int]>> { if n == 0 { 0 } else if n == 1 { "1" } else if n == 2 { 2.0 } else { [n] } }
// ---- chain5
@Tree func chain5(_ n: Int) -> some Any { if n == 0 { 0 } else if n == 1 { "1" } else if n == 2 { 2.0 } else if n == 3 { [3] } else { ["4"] } }
// ---- chain5Lines
@Lines func chain5Lines(_ n: Int) -> [String] { if n == 0 { 0 } else if n == 1 { "1" } else if n == 2 { } else if n == 3 { 3; 3 } else { "4" } }
// ---- chainOpen
@Tree func chainOpen(_ n: Int) -> Either<Either<Int, String>, Double>? { if n == 0 { 0 } else if n == 1 { "1" } else if n == 2 { 2.0 } }
// ---- switchPatterns
@Lines func switchPatterns(_ s: Shape) -> [String] {
    switch s {
    case .dot: "dot"
    case .line(let n) where n > 5: "long"; n
    case .line(1), .line(2): "short"
    case .line(let n): n
    case .box(w: let w, h: let h): let area = w * h; "area"; area
    case .name(let s): s; s.count
    case .group(let all): for one in all { switchPatterns(one) }
    }
}
// ---- switchValues
@Lines func switchValues(_ n: Int, _ t: String) -> [String] {
    switch (n, t) { case (0, _): "zero"; case (1...3, "a"): "few a"; case (let k, "b"), (let k, "c"): "bc \(k)"; case let (k, u) where k > 9: u; k; default: () }
    switch n { case ..<1: "low"; case 1, 2: n; default: "high" }
}
// ---- switchTyped
@Tree func switchTyped(_ s: Shape) -> Either<Either<Int, (Int, Int)>, Either<String, Double>> { switch s { case .line(let n): n; case .box(let w, let h): (w, h); case .name(let s): s; default: 0.5 } }
// ---- switchOptional
@Tree func switchOptional<T>(_ t: T?) -> Either<Many<T, [T]>, String> { switch t { case let t?: t; [t, t]; case nil: "nothing" } }
// ---- switchCast
@Lines func switchCast(_ a: Any) -> [String] { switch a { case let n as Int: n; case is Double: "double"; case let s as String: s; default: "unknown" } }
// ---- nested
@Lines func nested(_ n: Int, _ s: Shape) -> [String] {
    if n > 0 {
        switch s { case .line(let k): if k > n { "longer" } else { "shorter"; k }; case .dot: if n == 1 { "one dot" }; default: "other" }
    } else {
        for i in 0..<2 { if i == 0 { "even" } else { switch n { case 0: "nothing"; default: "minus" } } }
    }
}
// ---- nestedTyped
@Tree func nestedTyped(_ n: Int) -> Either<Either<Int, String>, [Int]?> { if n < 2 { if n == 0 { 0 } else { "one" } } else { if n == 2 { [n] } } }
// ---- loop
@Lines func loop(_ n: Int) -> [String] { for i in 0..<n where i != 1 { i; "i\(i)" }; for (k, c) in "ab".enumerated() { "\(c)\(k)" } }
// ---- loopTyped
@Tree func loopTyped<T>(_ all: [T]) -> Many<[Many<Int, T>], [Either<Int, String>]> { for (i, t) in all.enumerated() { i; t }; for i in 0..<all.count { if i == 0 { i } else { "\(i)" } } }
// ---- loopPatterns
@Lines func loopPatterns(_ all: [Int?], _ d: KeyValuePairs<String, Int>) -> [String] { for case let k? in all { k }; for (key, value) in d where value > 1 { key; value }; for _ in all { for c in "xy" { String(c) } } }
// ---- available
@Lines func available() -> [String] { if #available(macOS 27, *) { "27" }; if #available(macOS 99, *) { "99" } else { "before 99" }; if #available(macOS 99, *) { 99 } }
// ---- availableErased
@Hide func availableErased(_ n: Int) -> (Either<Hidden, Double>, Hidden?) { if #available(macOS 27, *) { n } else { 1.5 }; if #available(macOS 99, *) { "never" } }
// ---- unavailable
@Lines func unavailable(_ n: Int) -> [String] { if #unavailable(macOS 99) { "old" } else { "new" }; if #available(macOS 27, *), n > 1 { n } }
// ---- unavailableElse
@Lines func unavailableElse(_ n: Int) -> [String] { if #unavailable(macOS 27) { "old" } else { "new"; n } }
// ---- finalResult
@Lines func finalResult() -> [String] { }
// ---- doBlock
@Lines func doBlock(_ n: Int) -> [String] { do { let k = n + 1; k; do { let k = "inner \(k)"; k } }; n }
// ---- doTyped
@Tree func doTyped(_ n: Int) -> Many<Many<Int, String>, Int> { do { n; "in" }; n + 1 }
// ---- locals
@Lines func locals(_ n: Int) -> [String] {
    let a = say(n) + 1
    a
    let (b, c): (Int, String) = (a * 2, "c")
    var d = [b]
    d.append(a)
    d[0] += 1
    "\(d)"
    c
    let e: Int
    e = d.count
    e
    var f: String { "computed \(e)" }
    f
}
// ---- localsOnly
@Lines func localsOnly(_ n: Int) -> [String] { let k = say(n); _ = k; let _ = say(k + 1) }
// ---- shadow
@Lines func shadow(_ n: Int) -> [String] { n; if true { let n = "n\(n)"; n; if true { let n = n.count; n } }; n }
// ---- throwing
@Lines func throwing(_ n: Int) throws -> [String] { "start"; try risky(n); if n > 1 { try risky(n + 1) }; (try? risky(9)) == nil ? "caught" : "not" }
// ---- throwInside
@Lines func throwInside(_ n: Int) throws -> [String] { say("before"); n; if n == 1 { throw Oops(n: n) } else if n == 2 { "two" } else { for i in 0..<n { if i == 3 { throw Oops(n: 33) }; i } } }
// ---- throwingClosure
func throwingClosure(_ n: Int) -> String { do { return "\(try lines { "in"; try risky(n) })" } catch let e as Oops { return "caught \(e.n)" } catch { return "other" } }
// ---- waiting
func waitingValue(_ n: Int) async -> Int { await Task.yield(); return n * 3 }
@Lines func waiting(_ n: Int) async throws -> [String] { await waitingValue(n); if await waitingValue(n) > 3 { "big"; try risky(n) }; for i in 0..<2 { await waitingValue(i) } }
// ---- waitingClosure
func waitingClosure(_ n: Int) async throws -> [String] { try await waits { "a"; await Task.yield(); try risky(n) } }
// ---- closure
func closure(_ n: Int) -> [String] { lines { "a"; n; if n > 1 { "more" } } + lines({ n }) + lines { } }
// ---- closureParameters
func closureParameters(_ n: Int) -> [String] { linesOf(n) { k, name in k; name; k + n } + linesOf(1) { "\($0) \($1)"; $0 } + linesOf(2) { (_: Int, s: String) -> [String] in s } }
// ---- closureEscaping
func closureEscaping(_ n: Int) -> () -> [String] { var count = n; let made = later { count; count += 1; "now \(count)" }; count = 10; return made }
// ---- closureCaptureList
func closureCaptureList(_ a: Animal) -> () -> [String] { let k = 3; return later { [weak a, k, m = a.n * 2] in if let a { a.n } else { "gone" }; k; m } }
// ---- closureNested
func closureNested(_ n: Int) -> [String] { lines { "out"; lines { "in"; n; linesOf(n) { a, b in b; lines { a } } }; for i in 0..<2 { lines { i } } } }
// ---- closureTree
func closureTree(_ n: Int) -> String { let t = tree { n; tree { "x"; if n > 1 { 1.5 } }; treeOf([n]) { u in u; u.count } }; return "\(type(of: t)) \(t)" }
// ---- closureTwo
func closureTwo(_ n: Int) -> (Int, Int) { two { n; 1 } second: { n; 5 } }
// ---- closureInit
func closureInit(_ n: Int) -> [String] { Holder(n) { "made"; n }.with { h in h.n; if h.n > 1 { "big" } } }
// ---- memberwise
func memberwise(_ n: Int) -> ([String], Int) { let f = Fields(body: { "body"; n }, sum: { n; 2 }); return (f.body(), f.sum) }
// ---- closureReturn
func closureReturn(_ n: Int) -> [String] { lines { return ["plain"] } + lines { if n > 1 { return ["early"] }; return ["late"] } }
// ---- closureValue
func closureValue(_ n: Int) -> [String] { let plain: () -> [String] = { ["value \(n)"] }; return lines(plain) }
// ---- overloads
func overloads(_ n: Int) -> [String] { [pick { 1.5; Double(n) }, pick { "a"; n; "b" }, pick { if n > 0 { "yes" } }] }
// ---- genericBuilder
@Collect<String> func genericBuilder(_ n: Int) -> [String] { "a"; ["b", "c"]; if n > 1 { "d" }; if n == 1 { "x"; "y" } else { "p"; "q" }; for i in 0..<n { "\(i)" } }
// ---- genericBuilderOfT
@Collect<T> func genericBuilderOfT<T: Comparable>(_ a: T, _ b: T) -> [T] { a; if a < b { b }; [b, a]; max(a, b) }
// ---- genericBuilderClosure
func genericBuilderClosure(_ n: Int) -> ([Double], [Shape], Int) { (collect { 1; 2.5; Double(n) }, collect(Shape.self) { .dot; .line(n); if n > 1 { .name("n") } }, collect(Int8.self) { 1; 2 }.count) }
// ---- property
extension Holder { @Lines var property: [String] { n; if n > 1 { "big" }; make() } }
// ---- propertyGetSet
extension Holder { @Sum var propertyGetSet: Int { get { n; 1 } set { n = newValue; say("set") } } }
// ---- propertyStatic
extension Holder { @Lines static var propertyStatic: [String] { "static"; 1 } }
// ---- propertyGlobal
@Lines var propertyGlobal: [String] { "global"; 2 }
// ---- subscriptGetter
extension Holder { @Lines subscript(i: Int, s: String) -> [String] { s; for k in 0..<i { k * n } } }
// ---- subscriptGeneric
extension Bag { @Collect<T> subscript(times n: Int) -> [T] { get { items; for _ in 0..<n { items } } } }
// ---- genericMember
extension Bag { @Collect<(T, U)> func genericMember<U>(_ all: [U]) -> [(T, U)] { for t in items { for u in all { (t, u) } } } }
// ---- mutating
extension Holder { @Lines mutating func mutating() -> [String] { n += 1; n; n *= 2; "\(n)" } }
// ---- override
class Dog: Animal { @Product override func legs() -> Int { n; super.legs() } }
class Bird: Animal { override func legs() -> Int { 2 } }
// ---- localFunction
func localFunction(_ n: Int) -> [String] { @Lines func f(_ k: Int) -> [String] { k; if k > 0 { f(k - 1) } }; @Lines var v: [String] { n; "v" }; return f(n) + v }
// ---- defaultArgument
@Lines func defaultArgument(_ n: Int = 4, _ s: @autoclosure () -> String = "auto") -> [String] { n; s() }
// ---- inoutParameter
@Lines func inoutParameter(_ n: inout Int) -> [String] { n; n += 5; if n > 7 { n = 0; "reset" } else { n -= 1 } }
// ---- explicitReturn
@Lines func explicitReturn(_ n: Int) -> [String] { if n > 1 { return ["early"] }; return ["return \(n)"] }
// ---- explicitReturnInClosure
@Lines func explicitReturnInClosure(_ n: Int) -> [String] { n; { return "inner" }(); [1, 2].map { k in return "\(k)" } }
// ---- emptyBodies
@Sum func emptySum() -> Int { }
@Tree func emptyTree() -> Many< > { }
func emptyClosures() -> (Int, Int, String) { let t = two { } second: { }; return (t.0, t.1, "\(type(of: tree { }))") }
// ---- emptyBranches
@Lines func emptyBranches(_ n: Int) -> [String] { if n == 0 { } else { "x" }; if n == 1 { }; for _ in 0..<n { }; do { } }
// ---- manyComponents
@Sum func manyComponents(_ n: Int) -> Int { n; 1; 2; 3; 4; 5; 6; 7; 8; 9; 10; 11; 12; 13; 14; 15; 16; n * n; n + 1; n - 1 }
// ---- conditions
@Lines func conditions(_ n: Int) -> [String] {
    #if DEBUG_NEVER
    "never"
    #else
    "always"
    #endif
    if [1, 2, 3].contains(where: { $0 == n }) { "known" }
    for s in ["b", "a"].sorted(by: { $0 < $1 }) { s }
}
// ---- takesInType
struct TakesInType: Summed { var a: Int { 1; 2 } }
// ---- takesInExtension
extension Bare: Summed { var a: Int { 1; 3 } }
// ---- takesImplied
struct TakesImplied: RefinesMore { var a: Int { 1; 4 } }
extension Bare2: Refines { var a: Int { 1; 5 } }
// ---- takesFirstImplied
protocol RefinesAlso: Summed { }
extension Bare4: Refines { var a: Int { 1; 10 } }
extension Bare4: RefinesAlso { }
// ---- takesFromTwo
struct TakesFromTwo: Summed, SummedToo, NoBuilder { var a: Int { 1; 6 } }
// ---- takesFirstOfTwo
struct TakesFirstOfTwo: Summed { var a: Int { 1; 7 } }
extension TakesFirstOfTwo: Multiplied { }
// ---- takesMembers
struct TakesMembers: Requires { func f(_ n: Int) -> [String] { n; "f" }; func f(_ s: String) -> [String] { [s] }; static func make() -> [String] { "make"; 1 }; subscript(i: Int) -> [String] { if i > 0 { i } } }
// ---- takesAssociated
struct TakesAssociated: Part { var n: Int; var body: some Any { n; "part"; if n > 1 { 2.5 } } }
struct TakesAssociated2: Part { var n: Int; var body: Many<Int, String> { n; "two" } }
// ---- takesGeneric
struct TakesGeneric<T> { var t: T }
extension TakesGeneric: Summed where T == Int { var a: Int { t; t } }
// ---- takesClass
class TakesClass: Summed { var a: Int { 1; 8 } }
class TakesClassSub: TakesClass { override var a: Int { 9 } }
class TakesClassLate: NoConformance, Summed { override var a: Int { 1; 9 } }
// ---- takesOwn
struct TakesOwn: Summed { @Product var a: Int { 2; 5 } }
struct TakesOwnOfTwo: Summed, Multiplied { @Product var a: Int { 2; 6 } }
// ---- keepsInExtension
extension StatedByType { var a: Int { 1 } }
// ---- keepsInType
extension MemberInType: Summed { }
// ---- keepsImpliedElsewhere
extension Bare3: Refines { var a: Int { 1 } }
// ---- keepsReturn
struct KeepsReturn: Summed, Multiplied { var a: Int { return 1 } }
// ---- keepsOverride
class KeepsOverride: Animal { override func legs() -> Int { 6 } }
// ---- keepsParameter
struct KeepsParameter: Runs { func run(_ body: () -> Int) -> Int { body() } }
func keepsParameter<T: Runs>(_ t: T, _ k: KeepsParameter, _ n: Int) -> (Int, Int) { (t.run { n; 1 }, k.run { n }) }
// ---- keepsDefault
extension WithDefault { var a: Int { 5 } }
struct KeepsDefault: WithDefault { }
// ---- requirementCall
func requirementCall<P: Summed, R: Requires, B: Part>(_ p: P, _ r: R, _ b: B) -> String { "\(p.a) \(r.f(2)) \(R.make()) \(r[1]) \(b.body)" }
// ---- viewOne
import SwiftUI
@MainActor @ViewBuilder func viewOne() -> some View { Text("one") }
// ---- viewSeveral
import SwiftUI
@MainActor @ViewBuilder func viewSeveral(_ n: Int) -> some View { Text("a"); Image(systemName: "star"); Color.red; Spacer(); Text("\(n)").bold() }
// ---- viewNothing
import SwiftUI
@MainActor @ViewBuilder func viewNothing() -> some View { }
// ---- viewIf
import SwiftUI
@MainActor @ViewBuilder func viewIf(_ n: Int) -> some View { if n > 1 { Text("big") }; Divider() }
// ---- viewIfElse
import SwiftUI
@MainActor @ViewBuilder func viewIfElse(_ n: Int) -> some View { if n > 1 { Text("big") } else { Color.blue; Spacer() } }
// ---- viewIfLet
import SwiftUI
@MainActor @ViewBuilder func viewIfLet(_ s: String?) -> some View { if let s, !s.isEmpty { Text(s) } else if s == nil { EmptyView() } else { Divider() } }
// ---- viewSwitch
import SwiftUI
@MainActor @ViewBuilder func viewSwitch(_ s: Shape) -> some View { switch s { case .dot: Circle(); case .line(let n): Rectangle().frame(height: CGFloat(n)); case .box(let w, let h): Color.red.frame(width: CGFloat(w), height: CGFloat(h)); case .name(let s): Text(s); case .group: EmptyView() } }
// ---- viewStacks
import SwiftUI
@MainActor func viewStacks(_ n: Int) -> String { kind(VStack(alignment: .leading) { Text("top"); HStack { Text("left"); Spacer(); if n > 1 { Text("right") } }; ZStack { Color.red } }) }
// ---- viewForEach
import SwiftUI
@MainActor func viewForEach(_ all: [String]) -> String { kind(HStack { ForEach(all, id: \.self) { s in Text(s); Divider() }; ForEach(0..<3) { i in if i == 1 { Text("\(i)") } } }) }
// ---- viewBody
import SwiftUI
struct ViewBody: View { var n: Int; var body: some View { let title = "n is \(n)"; Text(title); if n > 1 { Text("more").italic() } } }
// ---- viewBodyInExtension
import SwiftUI
struct ViewBodyInExtension { var on: Bool }
extension ViewBodyInExtension: View { var body: some View { if on { Text("on") } else { Color.black } } }
// ---- viewParts
import SwiftUI
struct ViewParts: View { var n: Int; @ViewBuilder var top: some View { Text("top"); Divider() }; @ViewBuilder func bottom(_ k: Int) -> some View { if k > 0 { Text("k") } }; var body: some View { VStack { top; bottom(n) } } }
// ---- viewCard
import SwiftUI
struct ViewCard<Content: View, Footer: View>: View { let content: Content; let footer: Footer; init(@ViewBuilder content: () -> Content, @ViewBuilder footer: () -> Footer) { self.content = content(); self.footer = footer() }; var body: some View { content; footer } }
@MainActor func viewCard(_ n: Int) -> String { let c = ViewCard { Text("in"); Text("card") } footer: { if n > 1 { Text("foot") } }; return kind(c) + " " + kind(c.body) }
// ---- viewModifier
import SwiftUI
struct Framed: ViewModifier { var on: Bool; func body(content: Content) -> some View { if on { content.padding() } else { content } } }
@MainActor func viewModifier() -> String { kind(Text("m").modifier(Framed(on: true))) }
// ---- viewAvailable
import SwiftUI
@MainActor @ViewBuilder func viewAvailable() -> some View { if #available(macOS 27, *) { Text("27") } else { Color.red }; if #available(macOS 99, *) { Text("99") } }
// ---- viewReturn
import SwiftUI
@MainActor @ViewBuilder func viewReturn(_ n: Int) -> AnyView { if n > 1 { return AnyView(Text("early")) }; return AnyView(Color.red) }
// ---- viewGroups
import SwiftUI
@MainActor func viewGroups(_ n: Int) -> String { kind(Group { Section { Text("row"); Toggle("t", isOn: .constant(true)) } header: { Text("head") }; Button { say("tap") } label: { Image(systemName: "plus"); Text("add") } }) }
// ---- viewOverlay
import SwiftUI
@MainActor func viewOverlay(_ n: Int) -> String { kind(Color.red.overlay(alignment: .top) { Text("over"); if n > 1 { Circle() } }.background { Color.blue }) }

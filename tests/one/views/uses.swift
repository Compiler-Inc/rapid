// ---- two
@MainActor @ViewBuilder func twoViews() -> some View { Text("one"); Image("x") }
@MainActor func useTwo() { show("two", twoViews()) }
// ---- one
@MainActor @ViewBuilder func oneView() -> some View { Text("one") }
@MainActor func useOne() { show("one", oneView()) }
// ---- plain
@MainActor func plainView() -> some View { Text("plain") }
@MainActor func usePlain() { show("plain", plainView()) }
// ---- none
@MainActor @ViewBuilder func noView() -> some View { }
@MainActor func useNone() { show("none", noView()) }
// ---- twelve
@MainActor @ViewBuilder func manyViews() -> some View {
    Text("1"); Text("2"); Image("3"); Text("4"); Divider(); Text("6")
    Spacer(); Text("8"); Image("9"); EmptyView(); Text("11"); Text("12")
}
@MainActor func useMany() { show("many", manyViews()) }
// ---- body
struct Two: View {
    let name: String
    var body: some View {
        Text(name)
        Text("second")
    }
}
@MainActor func useBody() { showBody("body", Two(name: "n")); show("body as a view", Two(name: "m")) }
// ---- bodyOfOne
struct Single: View { var body: some View { Text("single") } }
@MainActor func useBodyOfOne() { showBody("body of one", Single()) }
// ---- ifElse
struct Either: View {
    let flag: Bool
    var body: some View { if flag { Text("yes") } else { Image("no") } }
}
@MainActor func useIfElse() { showBody("if", Either(flag: true)); showBody("else", Either(flag: false)) }
// ---- ifElseMore
@MainActor @ViewBuilder func branches(_ n: Int) -> some View {
    Text("before")
    if n == 0 { Text("zero"); Text("nothing") } else if n == 1 { Image("one") } else { Text("many") }
    Text("after")
}
@MainActor func useIfElseMore() { for n in 0..<3 { show("branch \(n)", branches(n)) } }
// ---- ifAlone
@MainActor @ViewBuilder func maybe(_ flag: Bool) -> some View { Text("always"); if flag { Text("maybe") } }
@MainActor func useIfAlone() { show("with", maybe(true)); show("without", maybe(false)) }
// ---- switch
enum Kind { case a, b(String), c }
@MainActor @ViewBuilder func kinds(_ k: Kind) -> some View {
    switch k {
    case .a: Text("a")
    case .b(let s): Text(s); Image("b")
    case .c: Divider()
    }
}
@MainActor func useSwitch() { show("a", kinds(.a)); show("b", kinds(.b("text"))); show("c", kinds(.c)) }
// ---- stack
@MainActor func stack() -> some View { VStack { Text("a"); Text("b") } }
@MainActor func useStack() { show("stack", stack()) }
// ---- stackArguments
@MainActor func stackWith() -> some View { VStack(alignment: .leading, spacing: 4) { Text("a"); Text("b") } }
@MainActor func useStackArguments() { show("stack with arguments", stackWith()) }
// ---- stackSomeArguments
@MainActor func stackSpacing() -> some View { VStack(spacing: 7) { Text("a"); Image("b") } }
@MainActor func stackAlignment() -> some View { VStack(alignment: .trailing) { Text("a"); Image("b") } }
@MainActor func useStackSomeArguments() { show("spacing", stackSpacing()); show("alignment", stackAlignment()) }
// ---- rowsAndDepth
@MainActor func depth() -> some View { HStack { Text("a"); ZStack { Image("b"); Text("c") } } }
@MainActor func useRowsAndDepth() { show("depth", depth()) }
// ---- nested
struct Nested: View {
    let rows: [String]
    var body: some View {
        VStack {
            Text("title")
            HStack { Row(title: "a"); Spacer(); Row(title: "b", count: 2) }
            if rows.isEmpty { Text("empty") }
        }
    }
}
@MainActor func useNested() { showBody("nested", Nested(rows: [])); showBody("nested", Nested(rows: ["r"])) }
// ---- group
@MainActor func grouped() -> some View { Group { Text("a"); Text("b"); Text("c") } }
@MainActor func useGroup() { show("group", grouped()) }
// ---- section
@MainActor func sectioned() -> some View { Section { Text("a"); Text("b") } header: { Text("head") } footer: { Text("foot") } }
@MainActor func useSection() { show("section", sectioned()) }
// ---- sectionHeader
@MainActor func sectionHeader() -> some View { Section { Text("a"); Text("b") } header: { Text("head") } }
@MainActor func useSectionHeader() { show("section with header", sectionHeader()) }
// ---- sectionPlain
@MainActor func sectionPlain() -> some View { Section { Text("a"); Text("b") } }
@MainActor func useSectionPlain() { show("section alone", sectionPlain()) }
// ---- erased
@MainActor func useErased() { print("erased", type(of: erase(TupleView((Text("a"), Image("b")))))) }
// ---- pair
@MainActor func pair() -> some View { Pair { Text("a"); Text("b") } second: { Image("c") } }
@MainActor func usePair() { show("pair", pair()) }
// ---- generic
@MainActor @ViewBuilder func around<V: View>(_ v: V) -> some View { Text("before"); v; Text("after") }
@MainActor func useGeneric() { show("around", around(Image("x"))); show("around twice", around(around(Text("y")))) }
// ---- genericStack
struct Card<Content: View>: View {
    let content: Content
    init(@ViewBuilder content: () -> Content) { self.content = content() }
    var body: some View { VStack { Text("card"); content } }
}
@MainActor func useGenericStack() { showBody("card", Card { Text("a"); Text("b") }) }
// ---- modifier
@MainActor @ViewBuilder func modified() -> some View { Text("a").padding(3); Text("b").opacity(0.5) }
@MainActor func useModifier() { show("modified", modified()) }
// ---- property
struct Parts: View {
    let n: Int
    @ViewBuilder var top: some View { Text("top"); Text("\(n)") }
    var body: some View { top; Divider() }
}
@MainActor func useProperty() { show("part", Parts(n: 3).top); showBody("parts", Parts(n: 4)) }
// ---- newerPlain
func newerPlain() -> [String] { [newer(1), Meter().read(1), Meter() + 1, Meter().again(1), gone(1)] }
@MainActor func useNewerPlain() { print("newer, plain", newerPlain()) }
// ---- newerAsked
func newerIf() -> [String] {
    if #available(macOS 26.1, *) { return [newer(1), Meter().read(1), Meter() + 1, Meter().again(1)] } else { return [newer(2)] }
}
func newerGuard() -> [String] { guard #available(macOS 26.1, *) else { return [newer(1)] }; return [newer(1)] }
func newerBeforeGuard() -> [String] { let a = newer(1); guard #available(macOS 26.1, *) else { return [a] }; return [a, newer(1)] }
func newerNotEnough() -> [String] { if #available(macOS 26.0.5, *) { return [newer(1)] }; return [] }
func newerOther() -> [String] { if #available(iOS 26.1, *) { return [newer(1)] }; return [] }
func newerAlso() -> Bool { if #available(macOS 26.1, *), newer(1) == "new" { return true }; return false }
func newerBehind() -> [String] { if #available(macOS 26.1, *) { }; return [newer(1)] }
@MainActor func useNewerAsked() {
    print("newer, asked", newerIf(), newerGuard(), newerBeforeGuard(), newerNotEnough(), newerOther(), newerAlso(), newerBehind())
}
// ---- newerAround
@available(macOS 26.1, *) func newerFunc() -> [String] { [newer(1), { newer(1) }()] }
func newerNext() -> [String] { [newer(1)] }
@available(macOS 26.1, *) struct NewerType { func f() -> String { newer(1) }; var v: String { newer(1) }; var stored = newer(1) }
struct NewerMember { @available(macOS 26.1, *) func f() -> String { newer(1) }; func g() -> String { newer(1) } }
@available(iOS 26.1, *) func newerElsewhere() -> String { newer(1) }
@MainActor func useNewerAround() {
    guard #available(macOS 26.1, *) else { return }
    print("newer, around", newerFunc(), newerNext(), NewerType().f(), NewerType().v, NewerType().stored, NewerMember().f(), NewerMember().g(), newerElsewhere())
}
// ---- newerValue
func newerValue() -> [String] { let f: (Int) -> String = Meter().read; return [f(1)] }
@MainActor func useNewerValue() { print("newer, as a value", newerValue()) }
// ---- defaults
@MainActor func lazy() -> some View { LazyVStack { Text("a"); Text("b") } }
@MainActor func lazyPinned() -> some View { LazyHStack(spacing: 2, pinnedViews: .sectionHeaders) { Text("a"); Text("b") } }
@MainActor func useDefaults() { show("lazy", lazy()); show("lazy, pinned", lazyPinned()) }
// ---- defaultsScroll
@MainActor func scrolled() -> some View { ScrollView { Text("a"); Text("b") } }
@MainActor func useDefaultsScroll() { show("scrolled", scrolled()) }
// ---- defaultsGrid
@MainActor func grid() -> some View { Grid { GridRow { Text("a"); Text("b") }; GridRow(alignment: .top) { Text("c") } } }
@MainActor func useDefaultsGrid() { show("grid", grid()) }
// ---- defaultsSwift
@MainActor func useDefaultsSwift() {
    print("split", [1, 0, 2, 0, 0, 3].split(separator: 0), [1, 0, 2, 0, 3].split(separator: 0, maxSplits: 1))
    print("joined", ["a", "b"].joined(), "abc".split(separator: "b"))
}
// ---- acrossFiles
struct Shown: View {
    let on: Bool
    var body: some View { if on { Text("on"); Text("really") } else { Image("off") } }
    static func made() -> some View { Text("made"); }
}
@MainActor @ViewBuilder func across(_ n: Int) -> some View { Text("\(n)"); if n > 1 { Text("more") } else { Image("less") } }
@MainActor var acrossProperty: some View { HStack { Text("p"); Text("q") } }
@MainActor func useAcrossFiles() { }
// ---- modifierChain
@MainActor func chain() -> some View {
    VStack { Text("a").padding(3).background(Color.red); Text("b").frame(width: 3).opacity(0.5); Image("c").resizable().padding() }
        .padding(.top, 4)
}
@MainActor func useModifierChain() { show("chain", chain()); show("alone", Text("t").padding().padding(2)) }
// ---- modifierOwn
extension View {
    func twice() -> some View { HStack { self; self } }
    @ViewBuilder func marked(_ on: Bool) -> some View { if on { self; Text("mark") } else { self } }
    func behind<V: View>(_ v: V) -> some View { ZStack { v; self } }
}
@MainActor func useModifierOwn() {
    show("twice", Text("t").twice().twice())
    show("marked", Text("t").marked(true)); show("not marked", Image("i").marked(false).twice())
    show("behind", Text("t").behind(Image("i")).behind(Text("u").padding(1)))
}
// ---- genericOwner
struct Pile<A: View, B: View> {
    let a: A, b: B
    @MainActor var both: some View { VStack { a; b } }
    @MainActor func with<C: View>(_ c: C) -> some View { HStack { a; b; c } }
    @MainActor static func only(_ a: A) -> some View { a.padding(1) }
}
@MainActor func useGenericOwner() {
    let p = Pile(a: Text("a"), b: Image("b"))
    show("both", p.both); show("with", p.with(Text("c"))); show("with both", p.with(p.both))
    show("only", Pile<Text, Image>.only(Text("o")))
}
// ---- genericKept
func evens<S: Sequence<Int>>(_ s: S) -> some Sequence<Int> { s.lazy.map { $0 * 2 } }
@MainActor func useGenericKept() {
    var kept = around(Text("one")); kept = around(Text("two")); show("kept", kept)
    let views = [around(Text("x")), around(Text("y"))]; print("views", views.count, type(of: views))
    print("evens", Array(evens(evens([1, 2, 3]))), type(of: evens(Set([1]))))
}
// ---- genericPair
func pairUp<A: Hashable, B: Equatable>(_ a: A, _ b: B) -> (some Hashable, some Equatable) { (a, [b]) }
@MainActor func useGenericPair() { let p = pairUp("a", 2); print("pair", p, p.0 == pairUp("a", 3).0, type(of: p)) }


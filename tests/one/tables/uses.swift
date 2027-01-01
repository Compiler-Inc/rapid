func equatable<T: Hashable>(_ a: T, _ b: T) -> Bool { eq(a, b) }
func outer<T: Sub>(_ a: T) -> String { showOuter(a) }
func assocInner<T: Outer>(_ a: T) -> String { showInner(a.a) }
func assocExtra<T: Sub>(_ a: T) -> String { showExtra(a.a) }
func assocBoth<T: Sub>(_ a: T) -> String { showExtra(a.a) + showInner(a.a) }
func iterator<T: Sequence>(_ a: T) -> Bool { pull(a.makeIterator()) }
func sequence<T: Collection>(_ a: T) -> Int { count(a) }
func slices<T: BidirectionalCollection>(_ a: T) -> Int { count(a[a.startIndex..<a.endIndex]) }
func indices<T: RandomAccessCollection>(_ a: T) -> Int { size(a.indices) }
func chain<T: Chain>(_ a: T) -> String { showChain(a.next.next) }
func holder<T: Holder>(_ a: T) -> String { showInner(a.items[a.items.startIndex]) }
func same<T: Outer, U: Sub>(_ t: T, _ u: U) -> String where T.A == U.A { showExtra(t.a) }
func pair<T: Equatable, U: Hashable>(_ a: Pair<T, U>) -> Bool { eq(a, a) }
func pairKnown(_ a: Pair<Int, [String]>) -> Bool { eq(a, a) }
func array<T: Hashable>(_ a: [T]) -> Bool { eq(a, a) }
func arrayHash<T: Hashable>(_ a: [T]) -> Bool { hash(a) }
func arrayKnown(_ a: [Int]) -> Bool { eq(a, a) }
func arrayCount(_ a: [Int]) -> Int { count(a) }
func arrayAny<T>(_ a: [T]) -> Int { count(a) }
func optional<T: Hashable>(_ a: T?) -> Bool { eq(a, a) }
func dictionary<T: Hashable>(_ a: [T: [T]]) -> Bool { eq(a, a) }
func known(_ a: Int) -> Bool { eq(a, 3) }
func own(_ a: One) -> Bool { eq(a, a) }
func ownInner(_ a: One) -> String { showInner(a) }
func generic<T>(_ a: Two<T>) -> String { showInner(a) }
func condition<T: Extra>(_ a: Two<T>) -> String { showExtra(a) }
func conditionDeep(_ a: Two<Two<One>>) -> String { showExtra(a) }
func derived(_ a: Derived) -> String { showInner(a) }
func bound<T: Base>(_ a: T) -> String { showInner(a) }
func genericClass(_ a: GDerived) -> String { showInner(a) }
func anyError(_ a: any Error) -> String { fault(a) }
func ownError(_ a: Fault) -> String { fault(a) }
func opened(_ a: any Inner) -> String { showInner(a) }
func openedBoth(_ a: any Inner & Extra) -> String { showExtra(a) + showInner(a) }
func openedSub(_ a: any Sub) -> String { showOuter(a) }
func described<T: BinaryInteger>(_ a: T) -> String { text(a) }
func foundation(_ a: Date, _ b: UUID) -> Bool { eq(a, a) && hash(b) }
func header(_ a: NSString) -> Bool { eq(a, a) }
func coded(_ a: [String: [Int]]) -> String { encode(a) }
func erased(_ a: [Int]) -> Bool { eq(AnyHashable(a), AnyHashable(a)) }
func boxed(_ a: One) -> any Inner { a }
func boxedArray<T: Hashable>(_ a: [T]) -> any Hashable { a }
func hidden(_ a: One) -> String { showInner(hide(a)) }
func hiddenExtra(_ a: One) -> String { showExtra(hide(a)) }
func hiddenEqual<T: Inner>(_ a: T) -> Bool { eq(hide(a), hide(a)) }
func hiddenFirst(_ a: Int) -> String { showInner(hideTwo(a).0) }
func hiddenSecond<T: Hashable>(_ a: T) -> String { showExtra(hideTwo(a).1) }
func hiddenSecondEqual(_ a: Int) -> Bool { eq(hideTwo(a).1, hideTwo(a).1) }
func hiddenOuter<T>(_ a: T) -> String { showOuter(hideOuter(a, 1)) }
func hiddenDeep<T>(_ a: T) -> String { showExtra(hideOuter(a, "u").a) }
func hiddenList<Z: Comparable>(_ a: Shelf<Z>) -> Int { count(a.list) + size(a.list) }
func hiddenArray(_ a: One) -> Bool { eq([hide(a)], [hide(a)]) }
func number(_ a: Int16) -> Int { make(a) }
func numberSmall(_ a: UInt32) -> Int8 { make(a) }
func numberWords(_ a: UInt64) -> Int { words(a) }
func numberDouble(_ a: Double) -> Double { scale(a) }
func numberAny<T: BinaryInteger>(_ a: T) -> Int { words(a) }
func stringUpper(_ a: String) -> String { upper(a) }
func substringUpper(_ a: Substring) -> String { upper(a) }
func near(_ a: Near) -> String { showOuter(a) }
func farther(_ a: Near) -> String { far(Farther.self, a) }
func localFarther(_ a: Near) -> String { struct Here: Far { typealias A = Near }; return far(Here.self, a) }
func localInner() -> String { struct Here: Inner { var a: Date; func inner() -> String { "here \(a == a)" } }; return Arr(t: One(n: 12)).inner() + Here(a: Date()).inner() }
func localTwice(_ a: Near) -> String { struct Deep: Far { typealias A = Near; var d: Date? }; return far(Deep.self, a) + far(Farther.self, a) + "\(Deep(d: nil).d == nil)" }
extension Owner { consuming func own(_ x: __owned T) -> String { "own" } }
extension OwnerOver { consuming func own(_ x: __owned T) -> String { "own over" } }

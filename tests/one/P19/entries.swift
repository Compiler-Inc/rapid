// The source of entries.tt: which accessors are made that nobody has written, and how, for each kind of property.
func n() -> Int { return n() }
protocol Q { var v: Int { get set } }
extension Q { var e: Int { get { return n() } set { } } ; var f: Int { get { return n() } nonmutating set { } } }
enum En { static var s: Int = n(); case a; var c: Int { get { return n() } nonmutating set { } }; var d: Int { return n() } }
struct G {
    var plain: Int
    let fixed: Int
    private var hidden: Int
    fileprivate(set) var half: Int
    private var watched: Int { didSet { } }
    var simple: Int { didSet { } }
    static var so: Int = n() { didSet { } }
    static var sv: Int = n()
    static let sl: Int = n()
    subscript(_ i: Int) -> Int { get { return i } set { } }
    subscript(_ s: String) -> Int { return n() }
    mutating func use() { watched = hidden }
}
public struct PG { public var a: Int; public internal(set) var b: Int; var c: Int { willSet { } } }
final class F { var a: Int; var o: Int { didSet { } }; init() { a = n(); o = n() } }
class K {
    private var a: Int
    final var b: Int
    private(set) var c: Int
    let l: Int
    weak var w: K?
    unowned var u: K
    static var s: Int = n()
    class var cv: Int { get { return n() } set { } }
    subscript(_ i: Int) -> Int { get { return a } set { } }
    init(_ k: K) { a = n(); b = n(); c = n(); l = n(); u = k }
}
extension K { var e: Int { get { return n() } set { } } }
struct Two<T> { var t: T; var p: (T, Int); var o: T? { willSet { } }; static var c: Int { get { return n() } set { } } }
class Gen<T> { var t: T; var o: [T] { didSet { } }; init(_ x: T, _ y: [T]) { t = x; o = y } }
class Sub<U>: Gen<[U]> { override var t: [U] { didSet { } }; override var o: [[U]] { willSet { } } }
actor A { var q: Int; init() { q = n() } }
var top: Int = n() { didSet { } }
var top2: Int { get { return n() } set { } }

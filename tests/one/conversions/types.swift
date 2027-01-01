import Foundation

func text(_ v: Any...) -> String { v.map { "\($0)" }.joined(separator: " ") }

class Animal { var name: String; init(_ n: String) { name = n }; func call() -> String { "a:" + name }; class var kind: String { "animal" } }
class Cat: Animal { override func call() -> String { "c:" + name }; override class var kind: String { "cat" }; var lives = 9 }
final class Lion: Cat, Loud { override func call() -> String { "l:" + name }; var volume: Int { 11 } }
protocol Loud { var volume: Int { get } }
protocol Quiet: Loud { var hush: String { get } }
extension Loud { func twice() -> Int { volume * 2 } }
struct Bell: Quiet, Hashable { var volume = 3; var hush: String { "sh\(volume)" } }
enum Horn: Loud { case small, big(Int); var volume: Int { switch self { case .small: 1; case .big(let n): n } } }

struct Inner { var n = 1; var tags: [String] = []; var maybe: Int?; mutating func bump() { n += 1 } }
struct Outer {
    var inner = Inner(); var list = [Inner(), Inner()]; var table: [String: Inner] = [:]; var other: Inner?
    nonisolated(unsafe) static var shared = Outer()
    private(set) var writes = 0
    var total: Int { get { inner.n + list.count } set { inner.n = newValue; writes += 1 } }
    var watched = 0 { didSet { writes += watched - oldValue } }
    subscript(i: Int) -> Int { get { list[i].n } set { list[i].n = newValue; writes += 10 } }
    subscript(name name: String) -> Inner? { get { table[name] } set { table[name] = newValue } }
    mutating func reset() { self = Outer(); inner = .init(n: 7) }
}
final class Holder { var outer = Outer(); var next: Holder?; weak var back: Holder?; let id: Int; init(_ id: Int) { self.id = id } }
struct Grid<T> { var cells: [[T]]; subscript(x: Int, y: Int) -> T { get { cells[y][x] } set { cells[y][x] = newValue } } }
enum Light { case red, green; mutating func toggle() { self = self == .red ? .green : .red } }
@propertyWrapper struct Clamped { private var v = 0; var wrappedValue: Int { get { v } set { v = min(newValue, 10) } }; var projectedValue: Clamped { get { self } set { self = newValue } }; init(wrappedValue: Int) { self.wrappedValue = wrappedValue } }
struct Knob { @Clamped var level = 4; var label = "k" }

func addOne(_ n: inout Int) { n += 1 }
func fill(_ p: UnsafeMutablePointer<Int>, _ n: Int) { for i in 0..<n { p[i] = i * i } }
func sum(_ p: UnsafePointer<Int>, _ n: Int) -> Int { (0..<n).reduce(0) { $0 + p[$1] } }
func bytes(_ p: UnsafePointer<CChar>) -> Int { strlen(p) }
func apply(_ f: (Lion) -> Animal, _ l: Lion) -> String { f(l).call() }
func volumeOf(_ l: any Loud) -> Int { l.volume }
func genericVolume<L: Loud>(_ l: L) -> Int { l.twice() }
func kindOf(_ t: Animal.Type) -> String { t.kind }

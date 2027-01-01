//# memberwise
struct Plain { var n: Int; let s: String }
let v = Plain(n: 1, s: "a")
//# memberwise wrong label
struct Plain { var n: Int }
let v = Plain(m: 1)
//# memberwise wrong type
struct Plain { var n: Int }
let v = Plain(n: "x")
//# memberwise default
struct Plain { var n = 3; var o: Int?; let s: String }
let v = Plain(s: "a"), w = Plain(n: 2, s: "b"), x = Plain(o: 4, s: "c")
//# memberwise missing
struct Plain { var n: Int; let s: String }
let v = Plain(n: 1)
//# memberwise fixed let
struct Plain { let n = 3 }
let v = Plain(n: 1)
//# memberwise generic
struct Box<T> { var value: T }
let v: Box<String> = Box(value: "x")
//# memberwise generic wrong
struct Box<T> { var value: T }
let v: Box<String> = Box(value: 1)
//# memberwise gone
struct Plain { var n: Int; init() { n = 1 } }
let v = Plain(n: 1)
//# memberwise beside extension
struct Plain { var n: Int }
extension Plain { init(twice m: Int) { n = 2 * m } }
let v = Plain(n: 1), w = Plain(twice: 2)
//# class init
class Root { var n = 1 }
let v = Root()
//# class init missing
class Root { var n: Int }
let v = Root()
//# subclass init
class Root { var n: Int; init(n: Int) { self.n = n } }
class Leaf: Root { var m = 2 }
let v = Leaf(n: 1)
//# subclass init gone
class Root { var n: Int; init(n: Int) { self.n = n } }
class Leaf: Root { init(both: Int) { super.init(n: both) } }
let v = Leaf(n: 1)
//# subclass init through two generic classes
class Root<A> { var a: A; init(a: A) { self.a = a } }
class Middle<B>: Root<[B]> { var m = 2 }
final class Leaf<C>: Middle<C?> { var l = "" }
let v = Leaf<Int>(a: [1, nil])
//# subclass init through two generic classes wrong
class Root<A> { var a: A; init(a: A) { self.a = a } }
class Middle<B>: Root<[B]> { var m = 2 }
final class Leaf<C>: Middle<C?> { var l = "" }
let v = Leaf<Int>(a: 1)
//# raw value
enum Level: Int { case low = 1, high }
let v: Int = Level.low.rawValue
let w: Level? = Level(rawValue: 2)
//# raw value wrong type
enum Level: Int { case low = 1, high }
let v: String = Level.low.rawValue
//# raw init wrong type
enum Level: String { case low, high }
let v = Level(rawValue: 1)
//# raw init is optional
enum Level: String { case low, high }
let v: Level = Level(rawValue: "low")
//# no raw value
enum Level { case low, high }
let v = Level.low.rawValue
//# all cases
enum Level: CaseIterable { case low, high }
let v: [Level] = Level.allCases
let n: Int = Level.allCases.count
//# all cases missing
enum Level { case low, high }
let v = Level.allCases
//# all cases through a generic function
enum Level: String, CaseIterable { case low, high }
func first<T: CaseIterable>(_ type: T.Type) -> T? { type.allCases.first }
let v: Level? = first(Level.self)
//# all cases type
enum Level: CaseIterable { case low, high }
let v: Level.AllCases = [.low]
//# equal enum
enum Level { case low, high }
let v = Level.low == .high, w = Level.low != Level.high
//# equal enum with payload
enum Level { case low(Int), high }
let v = Level.low(1) == .high
//# equal struct
struct Plain: Equatable { var n: Int }
let v = Plain(n: 1) == Plain(n: 2), w = Plain(n: 1) != Plain(n: 2)
//# equal struct not declared
struct Plain { var n: Int }
let v = Plain(n: 1) == Plain(n: 2)
//# equal struct with a part that is not
struct Part {}
struct Plain: Equatable { var n: Part }
//# hash value
struct Plain: Hashable { var n: Int }
let v: Int = Plain(n: 1).hashValue
var h = Hasher()
Plain(n: 1).hash(into: &h)
//# hash value of an enum
enum Level { case low, high }
let v: Int = Level.low.hashValue
//# hash value missing
struct Plain { var n: Int }
let v = Plain(n: 1).hashValue
//# own hash gives hash value
struct Plain: Hashable { var n: Int; func hash(into h: inout Hasher) { h.combine(n) } }
let v: Int = Plain(n: 1).hashValue
//# key of a dictionary
struct Plain: Hashable { var n: Int }
let v: [Plain: Int] = [Plain(n: 1): 1]
let w: Set<Plain> = [Plain(n: 1)]
//# key of a dictionary that is not hashable
struct Plain { var n: Int }
let w: Set<Plain> = [Plain(n: 1)]
//# comparable enum
enum Level: Comparable { case low, high }
let v = Level.low < .high, w = [Level.low, .high].sorted(), x = Level.low >= Level.high
//# comparable enum with payload
enum Level: Comparable { case low(Int), high }
let v = Level.low(1) < .high, w = [Level.low(1), .high].max()
//# comparable enum not declared
enum Level { case low, high }
let v = Level.low < .high
//# comparable struct
struct Plain: Comparable { var n: Int }
//# codable
struct Plain: Codable { var n: Int; var s: String? }
func make(_ d: any Decoder) throws -> Plain { try Plain(from: d) }
func put(_ p: Plain, _ e: any Encoder) throws { try p.encode(to: e) }
//# decodable only
struct Plain: Decodable { var n: Int }
func put(_ p: Plain, _ e: any Encoder) throws { try p.encode(to: e) }
//# not codable
struct Plain { var n: Int }
func make(_ d: any Decoder) throws -> Plain { try Plain(from: d) }
//# codable needs try
struct Plain: Codable { var n: Int }
func put(_ p: Plain, _ e: any Encoder) { p.encode(to: e) }
//# codable part that is not
struct Part {}
struct Plain: Codable { var n: Part }
//# codable class
class Root: Codable { var n = 1 }
class Leaf: Root {
    var m: Int
    enum Keys: String, CodingKey { case m }
    required init(from decoder: any Decoder) throws {
        let c = try decoder.container(keyedBy: Keys.self)
        m = try c.decode(Int.self, forKey: .m)
        try super.init(from: decoder)
    }
    override func encode(to encoder: any Encoder) throws {
        try super.encode(to: encoder)
        var c = encoder.container(keyedBy: Keys.self)
        try c.encode(m, forKey: .m)
    }
}
//# coding keys
enum Keys: String, CodingKey { case a, b = "bee" }
let v: String = Keys.a.stringValue, w: Int? = Keys.b.intValue, x: Keys? = Keys(stringValue: "a")
//# coding keys without raw type
enum Keys: CodingKey { case a, b }
let v: String = Keys.a.stringValue, x: Keys? = Keys(stringValue: "a"), y: Keys? = Keys(intValue: 1)
//# coding keys wrong label
enum Keys: CodingKey { case a, b }
let v = Keys(rawValue: "a")
//# json
import Foundation
struct Plain: Codable { var n: Int }
let data: Data = try JSONEncoder().encode(Plain(n: 1))
let back: Plain = try JSONDecoder().decode(Plain.self, from: data)
let many: [Plain] = try JSONDecoder().decode([Plain].self, from: data)
//# json not codable
import Foundation
struct Plain { var n: Int }
let data = try JSONEncoder().encode(Plain(n: 1))
//# option set
struct Flags: OptionSet {
    let rawValue: Int
    static let a = Flags(rawValue: 1), b = Flags(rawValue: 2)
    static let both: Flags = [.a, .b]
}
var v: Flags = [.a]
v.insert(.b)
let r: Flags? = v.remove(.a)
let c: Bool = v.contains(.b), u: Flags = v.union(.a), e: Flags = [], i = Flags()
//# option set wrong element
struct Flags: OptionSet { let rawValue: Int }
var v: Flags = []
v.insert(1)
//# wrapper
@propertyWrapper struct Twice { var wrappedValue: Int; var projectedValue: String { "\(wrappedValue)" } }
struct User { @Twice var n = 1; func f() -> Int { n + _n.wrappedValue }; func g() -> String { $n } }
let v: String = User().$n
let w = User(n: 3)
//# wrapper projected type
@propertyWrapper struct Twice { var wrappedValue: Int; var projectedValue: String { "\(wrappedValue)" } }
struct User { @Twice var n = 1 }
let v: Int = User().$n
//# wrapper without projection
@propertyWrapper struct Twice { var wrappedValue: Int }
struct User { @Twice var n = 1 }
let v = User().$n
//# wrapper storage is private
@propertyWrapper struct Twice { var wrappedValue: Int }
struct User { @Twice var n = 1 }
let v = User()._n
//# published
import Combine
final class Player: ObservableObject {
    @Published var volume = 1
    func watch() -> AnyCancellable { $volume.sink { (v: Int) in _ = v } }
}
let p = Player()
let v: Published<Int>.Publisher = p.$volume
let w: Int = p.volume
p.objectWillChange.send()
//# published wrong value
import Combine
final class Player: ObservableObject { @Published var volume = 1 }
let w: String = Player().volume
//# state
import SwiftUI
struct Panel: View {
    @State private var on = false
    @Binding var text: String
    var body: some View { Toggle("x", isOn: $on) }
}
@MainActor func make(_ b: Binding<String>) -> Panel { Panel(text: b) }
//# binding takes a binding
import SwiftUI
struct Panel: View { @Binding var text: String; var body: some View { Text(text) } }
@MainActor func make() -> Panel { Panel(text: "x") }
//# environment
import SwiftUI
struct Panel: View {
    @Environment(\.lineLimit) var limit
    let width: Int
    var body: some View { Text("\(limit ?? width)") }
}
@MainActor func make() -> Panel { Panel(width: 1) }
//# environment wrong label
import SwiftUI
struct Panel: View {
    @Environment(\.lineLimit) var limit
    let width: Int
    var body: some View { Text("x") }
}
@MainActor func make() -> Panel { Panel(height: 1) }
//# environment own key
import SwiftUI
struct GapKey: EnvironmentKey { static let defaultValue: Double = 4 }
extension EnvironmentValues { var gap: Double { get { self[GapKey.self] } set { self[GapKey.self] = newValue } } }
let v: Double = EnvironmentValues().gap
//# identifiable class
final class Item: Identifiable { var n = 1 }
let v: ObjectIdentifier = Item().id
//# error description
import Foundation
struct Fault: Error { var n: Int }
let v: String = Fault(n: 1).localizedDescription
//# sendable value
struct Plain { var n: Int }
func send<T: Sendable>(_ t: T) {}
send(Plain(n: 1))
//# sendable metatype
final class Ref { var n = 1 }
func send<T: SendableMetatype>(_ t: T) {}
send(Ref())
//# member through a condition
protocol Mark {}
extension Mark { func label() -> String { "ok" } }
struct Box<T> { let value: T }
extension Box: Mark where T == Int {}
let v: String = Box(value: 2).label()
//# member through a condition that fails
protocol Mark {}
extension Mark { func label() -> String { "ok" } }
struct Box<T> { let value: T }
extension Box: Mark where T == Int {}
let v = Box(value: true).label()
//# library type through a condition
protocol Mark {}
extension Mark { func label() -> String { "ok" } }
extension Array: Mark where Element == Int {}
let v: String = [1].label()
//# library type through a condition that fails
protocol Mark {}
extension Mark { func label() -> String { "ok" } }
extension Array: Mark where Element == Int {}
let v = ["a"].label()
//# box opened for a call
protocol Shape { var n: Int { get } }
struct Dot: Shape { var n = 1 }
func area<T: Shape>(_ t: T) -> Int { t.n }
let s: any Shape = Dot()
let v: Int = area(s)
//# two boxes are not opened together
protocol Shape { var n: Int { get } }
struct Dot: Shape { var n = 1 }
func area<T: Shape>(_ t: T, _ u: T) -> Int { t.n }
let s: any Shape = Dot()
let v = area(s, s)
//# list of boxes is not opened
protocol Shape { var n: Int { get } }
struct Dot: Shape { var n = 1 }
func area<T: Shape>(_ t: [T]) -> Int { t.count }
let s: [any Shape] = [Dot()]
let v = area(s)
//# header class takes initializers
import Foundation
let list: [Any] = [1, 2]
let v = NSMutableArray(array: list), w = NSMutableArray(capacity: 3)
//# header class states an initializer again
import Foundation
let list: [Any] = [1, 2]
let v = NSCountedSet(array: list), w = NSCountedSet(capacity: 3), n: Int = v.count(for: 1)
//# header initializer wrong label
import Foundation
let w = NSCountedSet(size: 3)
//# own member before a global of its name
let lines = [1]
protocol Reader: AnyObject {}
final class Panel: Reader { var lines: [String] = []; func add() { lines.append("x") } }
//# own member before a library function
enum Unit: String { case a; static let all: [Unit] = [.a]; static func f() -> Int { var n = 0; for u in all { n += u.rawValue.count }; return n } }
protocol Store { associatedtype Item; var all: [Item] { get } }
extension Store { func g() -> Int { all.count } }
//# member of a header protocol
import Foundation
final class Robot: NSObject { @objc func say(_ s: String) {} }
let v = Robot().perform(#selector(Robot.say(_:)), with: "x")
let w: Bool = Robot().responds(to: #selector(Robot.say(_:)))
//# requirement that is not met
protocol Shape { func area() -> Int }
struct Dot: Shape {}
//# actor
actor Counter { var n = 1; func up() { n += 1 } }
func f(_ c: Counter) async { await c.up() }
let v = Counter()
//# case as a function
enum Tree { case leaf(Int), node(l: Int, r: Int) }
let v: (Int) -> Tree = Tree.leaf, w = Tree.node(l: 1, r: 2), x = [1, 2].map(Tree.leaf)
//# case wrong label
enum Tree { case leaf(Int), node(l: Int, r: Int) }
let w = Tree.node(l: 1, x: 2)
//# conditions, never and an error
struct T<F> { }
extension T where F == Never { init(_ f: () -> Void) {} }
extension T where F == any Error { init(_ f: () throws -> Void) {} }
func g() { let t = T { }; let u: T<Never> = t; _ = u }
//# conditions, static never and an error
struct T<F> { }
extension T where F == Never { static func d(_ f: () -> Void) -> T<Never> { fatalError() } }
extension T where F == any Error { static func d(_ f: () throws -> Void) -> T<any Error> { fatalError() } }
func g() { let t = T.d { }; let u: T<Never> = t; _ = u }
//# conditions, class and subclass
class A {}
class B: A {}
struct T<F> { }
extension T where F == B { init(_ f: Int) {} }
extension T where F == A { init(_ f: Int) {} }
func g() { let t = T(1); let u: T<B> = t; _ = u }
//# conditions, a value and Any
struct T<F> { }
extension T where F == Int { init(_ f: Int) {} }
extension T where F == Any { init(_ f: Int) {} }
func g() { let t = T(1); let u: T<Int> = t; _ = u }
//# conditions, two values
struct T<F> { }
extension T where F == Double { init(_ f: Int) {} }
extension T where F == Int { init(_ f: Int) {} }
func g(_ b: Int) { let t = T(b); _ = t }
//# conditions, never and a value
struct T<F> { }
extension T where F == Never { init(_ f: Int) {} }
extension T where F == String { init(_ f: Int) {} }
func g(_ b: Int) { let t = T(b); _ = t }
//# conditions, two parameters that disagree
struct T<F, G> { }
extension T where F == Never, G == any Error { init(_ f: Int) {} }
extension T where F == any Error, G == Never { init(_ f: Int) {} }
func g(_ b: Int) { let t = T(b); _ = t }
//# task without an error
func g() { let t = Task { 1 }; let u: Task<Int, Never> = t; _ = u }
//# task with an error
struct E: Error {}
func g() { let t = Task { throw E() }; let u: Task<Void, any Error> = t; _ = u }
//# value of Void
typealias Unit = Void
let a: Void = Unit(), b: Void = Void()
//# value of Void, wrong type
let a: String = Void()
//# enum without cases compared
enum E {}
func f(_ a: E, _ b: E) -> Bool { a == b }
//# enum with two cases compared
enum E { case a, b }
func f(_ a: E, _ b: E) -> Bool { a == b && a.hashValue == b.hashValue }

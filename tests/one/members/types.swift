import Foundation

enum Phase { case idle, running(Int), done }

extension Phase: Equatable {
    static func == (a: Phase, b: Phase) -> Bool {
        switch (a, b) {
        case (.idle, .idle), (.done, .done): true
        case let (.running(x), .running(y)): x / 10 == y / 10
        default: false
        }
    }
}

enum Tab: String { case home, chat, trips }

struct Tag: Hashable { var id: String; var rank: Int }

final class Card: Equatable {
    let id: Int
    init(_ id: Int) { self.id = id }
    static func == (a: Card, b: Card) -> Bool { a.id == b.id }
    static func != (a: Card, b: Card) -> Bool { !(a == b) }
}

struct Money { var cents: Int }

func == (a: Money, b: Int) -> Bool { a.cents == b * 100 }
func < (a: Money, b: Money) -> Bool { a.cents < b.cents }

struct Call { var phase: Phase; var tab: Tab?; var tag: Tag? }

func text(_ v: Any...) -> String { v.map { "\($0)" }.joined(separator: " ") }

let one = Tag(id: "a", rank: 1), two = Tag(id: "b", rank: 2)
let maybeTag: Tag? = two, noTag: Tag? = nil
let call: Call? = Call(phase: .running(4), tab: .home, tag: one)
let noCall: Call? = nil

struct Spot: Equatable { var x = 0.0, y = 0.0; static let origin = Spot() }
struct Pair<A, B> { var a: A; var b: B }
extension Pair: Equatable where A: Equatable, B: Equatable {}

class Base { var name = "base"; var size: CGFloat = 2; func grow(by n: Int) -> Int { n }; class var kind: String { "B" }; init() {} }
class Leaf: Base { var extra: Int? = 3; override class var kind: String { "L" } }
final class Tip: Leaf { var tag: Tag? = one }

protocol Named { var name: String { get }; static var standard: Self { get } }
extension Named { var loud: String { name.uppercased() } }
struct Dog: Named { var name = "dog"; static var standard: Dog { Dog(name: "std") } }
extension Named where Self == Dog { static var small: Dog { Dog(name: "small") } }
func called<T: Named>(_ t: T) -> String { t.loud }

struct Style: OptionSet { let rawValue: Int; static let bold = Style(rawValue: 1), thin = Style(rawValue: 2); static let all: Style = [.bold, .thin] }
struct Row { var title = "t"; var style: Style = []; var done: (() -> Int)?; var spot: Spot? = nil; var tint: Tint = .red }
enum Tint: CaseIterable { case red, green, blue; static let main = Tint.green; static func mixed(_ n: Int) -> Tint { allCases[n % 3] } }
struct Box<T> { var value: T; var list: [T] = []; static func make(_ t: T) -> Box { Box(value: t) } }

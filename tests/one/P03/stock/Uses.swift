import Foundation

typealias Work<Input> = (Input) async throws -> Void
typealias Both = Named & Sendable

@MainActor protocol Screen {
    func show(_ text: String)
}

@MainActor final class Page: Screen {
    var lines: [String] = []
    func show(_ text: String) { lines.append(text) }
    nonisolated func plain() {}
    static let shared = Page()
}

actor Bank {
    private var total = 0
    let name: String
    init(name: String) { self.name = name }
    func add(_ amount: Int) -> Int { total += amount; return total }
    nonisolated var title: String { name }
}

@objc protocol Listening {
    func heard(_ text: String)
    @objc optional func stopped(after count: Int) -> Bool
}

class Ear: NSObject, Listening {
    @objc dynamic var volume = 1
    func heard(_ text: String) {}
    func own() {}
    override init() { super.init() }
    override func isEqual(_ object: Any?) -> Bool { false }
}

class LeftEar: Ear {
    let side: String
    init(side: String) { self.side = side; super.init() }
    override func heard(_ text: String) {}
}

struct Handlers {
    var onDone: (@MainActor (Int) -> Void)?
    var send: @Sendable (Shape) -> Void
    var parts: (Int, name: String)
    var kind: any Named.Type
    var any: Any, object: AnyObject
    var numbers: [Int: Set<String>]
}

func each<each Item>(_ items: repeat each Item) -> (repeat each Item) { (repeat each items) }
func sum(_ numbers: Int..., start: Int = 0, line: Int = #line) -> Int { start }
func apply(_ work: @escaping @Sendable () -> Int, or other: @autoclosure () -> Int, to value: inout Int) throws {}
func shown(_ flag: Bool) -> some Equatable { flag }
func largest<C: Collection>(in list: C) -> C.Element? where C.Element: Comparable { list.first }
func take(_ list: any Sized<Int>, _ ticket: consuming Ticket) async -> Int { list[at: 0] }

extension Array where Element: Named {
    var labels: [Element.Label] { map { $0.label } }
    mutating func addAll(_ more: Self) { append(contentsOf: more) }
}

infix operator <+>: AdditionPrecedence
precedencegroup Loose {
    associativity: left
    higherThan: AssignmentPrecedence
}
func <+> (a: Int, b: Int) -> Int { a + b }

nonisolated(unsafe) var counter = 0
let greeting: String = "hello"
var doubled: Int { get { counter * 2 } set { counter = newValue / 2 } }

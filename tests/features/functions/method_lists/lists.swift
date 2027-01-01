// The name of a method in a static context, without an instance, is a function that takes the instance first.
import Foundation

final class Counter {
    let n: Int
    init(n: Int) { self.n = n }
    func one() { print("one", n) }
    func two(_ x: Int) throws -> Int { x + n }
    func many(_ x: Int, by y: Int) -> Int { x * y + n }
    func text(_ s: String) -> String { s + "\(n)" }
    static func three() -> Int { 3 }
    static let list = [("one", one)]
    nonisolated(unsafe) static let typed: [(String, (Counter) -> () -> Void)] = [("one", one)]
    nonisolated(unsafe) static var made = two
    nonisolated(unsafe) static let direct: (Counter) -> (Int) throws -> Int = two
    static let labelled = (many, many(_:by:))
    static var computed: (Counter) -> () -> Void { one }
    static let own = three
    static func apply(_ c: Counter) throws -> Int {
        one(c)()
        let kept = text
        print(kept(c)("kept"), text(c)("text"))
        return try two(c)(7) + many(c)(2, by: 3)
    }
}

struct Value {
    var n = 2
    func get() -> Int { n }
    static let all = [("get", get), ("again", get)]
    static func names() -> [Int] { [Value(n: 1), Value(n: 5)].map { get($0)() } }
}

struct Box<T> {
    var item: T
    func inside() -> T { item }
    func with<U>(_ u: U) -> String { "\(item) \(u)" }
    static func open(_ b: Box) -> T { inside(b)() }
    static var getter: (Box) -> () -> T { inside }
}

protocol Named { var name: String { get } }
extension Named {
    func hello() -> String { "hello " + name }
    static func greet(_ x: Self) -> String { hello(x)() }
}
struct Person: Named { let name: String }

enum Way {
    case up, down
    func turned() -> Way { self == .up ? .down : .up }
    nonisolated(unsafe) static let all: [(Way) -> () -> Way] = [turned]
}

class Suite: NSObject {
    func testOne() { print("first") }
    func testTwo() throws { print("second") }
    class var allTests: [(String, (Suite) -> () throws -> Void)] { [("testOne", testOne), ("testTwo", testTwo)] }
    nonisolated(unsafe) static var found = [("testOne", testOne)]
    nonisolated(unsafe) static var throwing = [("testOne", testOne), ("testTwo", testTwo)]
}
extension Suite { nonisolated(unsafe) static var more = [("testTwo", testTwo)] }
final class Below: Suite {
    override func testOne() { print("below") }
    nonisolated(unsafe) static var below = [("testOne", testOne), ("testThree", testThree)]
    func testThree() { print("third") }
}

@MainActor final class Screen {
    var shown = 0
    func show(_ n: Int) { MainActor.assertIsolated(); shown += n }
    func total() -> Int { MainActor.assertIsolated(); return shown }
    static let steps = [("show", show)]
    static func run() -> Int {
        let s = Screen()
        steps[0].1(s)(3)
        show(s)(4)
        return total(s)()
    }
}
nonisolated func outside() async -> Int {
    let s = await Screen()
    await Screen.show(s)(5)
    return await Screen.total(s)()
}

func kinds() {
    let c = Counter(n: 1), v = Value()
    print(type(of: Counter.one(c)), type(of: Value.get(v)), type(of: [Value.get(v)]), type(of: ["a": Value.get, "b": Value.get]))
    let mixed = [("one", Suite.testOne), ("two", Suite.testTwo)], closures = [c.one, { print("closure") }]
    print(type(of: mixed), type(of: closures), type(of: [[Value.get(v)], []]))
    for f in closures { f() }
}

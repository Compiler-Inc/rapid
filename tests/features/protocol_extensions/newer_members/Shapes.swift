import Foundation

protocol Shape {
    static var family: String { get }
    var name: String { get set }
    init(side: Int)
    subscript(index: Int) -> String { get }
    func area() -> Int
    static func + (a: Self, b: Self) -> Self
}

protocol Blank { init() }

extension Shape {
    static var family: String { "default family" }
    var name: String { get { "default name" } set {} }
    subscript(index: Int) -> String { "default \(index)" }
    func area() -> Int { -1 }
    static func + (a: Self, b: Self) -> Self { b }
}

extension Shape where Self: Blank {
    init(side: Int) { self.init() }
}

/// Everything here is newer than what asks for it, so the table takes the defaults.
struct Later: Shape, Blank {
    var side = 0

    init() {}
    @available(macOS 99, iOS 99, *) init(side: Int) { self.side = side }
    @available(macOS 99, iOS 99, *) static var family: String { "own family" }
    @available(macOS, introduced: 99) @available(iOS, introduced: 99)
    var name: String { get { "own name" } set {} }
    @available(macOS 99, iOS 99, *) subscript(index: Int) -> String { "own \(index)" }
    @available(macOS 99, iOS 99, *) static func + (a: Later, b: Later) -> Later { a }
}

@available(macOS 99, iOS 99, *)
extension Later {
    func area() -> Int { side * side }
}

/// Old enough, or for another system: these win.
struct Always: Shape {
    var side: Int
    var text = "own name"

    @available(macOS 11, iOS 14, *) init(side: Int) { self.side = side }
    @available(watchOS 99, tvOS 99, *) static var family: String { "own family" }
    @available(macOS, introduced: 11, deprecated: 99) @available(iOS, introduced: 14, deprecated: 99)
    var name: String { get { text } set { text = newValue } }
    subscript(index: Int) -> String { "own \(index)" }
    func area() -> Int { side * side }
    static func + (a: Always, b: Always) -> Always { Always(side: a.side + b.side) }
}

/// Among extensions too, and before the more special protocol counts.
protocol Solid: Shape {}

extension Solid {
    @available(macOS 99, iOS 99, *) func area() -> Int { 6 }
}

struct Cube: Solid {
    init(side: Int) {}
}

class Base {
    required init(side: Int) {}
    @available(macOS 99, iOS 99, *) func area() -> Int { 1 }
}

final class Derived: Base, Shape {
    static func + (a: Derived, b: Derived) -> Derived { a }
}

/// A generic member that is old enough goes before one of the very type that is not.
protocol Reader { func read(_ x: Int) -> String }

struct Tape: Reader {
    func read<T>(_ x: T) -> String { "any \(x)" }
    @available(macOS 99, iOS 99, *) func read(_ x: Int) -> String { "int \(x)" }
}

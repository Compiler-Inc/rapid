import Foundation

public protocol Named {
    associatedtype Label: Equatable
    var label: Label { get }
    static var count: Int { get set }
    mutating func rename(to label: Label) throws
    init(label: Label)
}

public protocol Sized<Unit>: AnyObject {
    associatedtype Unit
    subscript(at index: Int) -> Unit { get }
}

open class Shape {
    public var sides: Int
    let id: Int
    private(set) var changes = 0
    weak var parent: Shape?
    lazy var text: String = "shape"
    public init(sides: Int) { self.sides = sides; id = 1 }
    init(id: Int, copies: Int = 1) { sides = copies; self.id = id }
    public required init?(text: String) { return nil }
    convenience init() { self.init(sides: 3) }
    open func area(scale: Double = 1) -> Double { scale }
    class func make() -> Shape { Shape() }
    static func reset() {}
    deinit {}
}

final class Square: Shape {
    var side = 2.0
    override var sides: Int { didSet { side += 1 } }
    init(side: Double) { self.side = side; super.init(sides: 4) }
    required init?(text: String) { super.init(sides: 4) }
    override func area(scale: Double) -> Double { side * side * scale }
}

class Same: Shape {}

struct Pair<First, Second> where First: Hashable {
    var first: First
    private var hidden: Second?
    struct Inner<Third> { let third: Third; let first: First }
    static var limit: Int { 4 }
    func swapped<T: Sequence>(_ others: T, by change: (T.Element) -> Second) -> [Second] where T.Element == First {
        others.map(change)
    }
    subscript(_ i: Int) -> First { first }
    subscript(name i: String) -> Second? { get { hidden } set { hidden = newValue } }
}

extension Pair: Equatable where Second: Equatable {
    fileprivate var both: (First, Second?) { (first, hidden) }
}

public enum Choice<Value>: Sendable where Value: Sendable {
    case none
    case one(Value)
    case many(Value, rest: [Value])
    indirect case deep(Choice<Value>)
    var isNone: Bool { if case .none = self { true } else { false } }
}

struct Ticket: ~Copyable {
    let number: Int
    consuming func use() -> Int { number }
    borrowing func peek() -> Int { number }
    deinit {}
}

fileprivate struct Secret { var a = 1; let b: Int; private var c: Int? }
private func secret(_ s: Secret) -> Secret { s }

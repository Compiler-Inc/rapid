// `@abi` gives a declaration the symbols of another one.
public protocol Shape { associatedtype Side; var sides: [Side] { get } }

@abi(func before(_: Int) -> Int)
public func after(_ x: Int) -> Int { x }

@abi(func many<T>(_ x: T) -> T)
public func one<T: Sendable>(_ x: T) -> T { x }

@abi(func old<S: Shape>(shape: S, by: (S.Side) throws -> Bool) rethrows -> [S.Side])
public func new<S: Shape>(_ shape: S, where test: (S.Side) throws -> Bool) rethrows -> [S.Side] { try shape.sides.filter(test) }

@abi(func slow(_: Int) async throws)
public func quick(count: Int) async throws {}

@abi(var oldCount: Int)
public var newCount: Int { get { 1 } set {} }

public func plain(_ x: Int) -> Int { x }

public struct Box<Element> {
    var items: [Element] = []

    @abi(init(old: [Element]))
    public init(new: [Element]) { items = new }

    @abi(subscript(old: Int) -> Element)
    public subscript(new: Int) -> Element { get { items[new] } set { items[new] = newValue } }

    @abi(static func make() -> Box<Element>)
    public static func made() -> Self { Box(new: []) }

    @abi(mutating func addOne(_: Element))
    public mutating func add(_ x: Element) { items.append(x) }

    @abi(func fileOnly())
    private func hidden() {}

    @abi(var size: Int)
    public var count: Int { items.count }

    public func plain() {}
}

public class Base {
    public init() {}

    @abi(func oldMethod())
    public func newMethod() {}

    @abi(final func oldFinal(x: Int))
    public final func newFinal(_ x: Int) {}
}

extension Base {
    @abi(func oldAdded() -> Base?)
    public func added() -> Base? { nil }
}

extension Box where Element == Int {
    @abi(func total() -> Int)
    public func sum() -> Int { items.reduce(0, +) }
}

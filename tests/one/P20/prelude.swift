// The library of the examples in this folder. Module H is what they call: `yes` and `no` ask, `a`, `b`, `c`, `d` leave a
// trace, `make...` give new values.
// module: Swift
public typealias AnyObject = Builtin.AnyObject
public typealias Void = ()
public protocol Copyable {}
public protocol Escapable {}
@_marker public protocol Sendable {}
@frozen public enum Never {}
@frozen public enum Optional<Wrapped> { case none; case some(Wrapped) }
@frozen public struct Int { @usableFromInline var _value: Builtin.Int64 }
public protocol ExpressibleByBooleanLiteral { associatedtype BooleanLiteralType: _ExpressibleByBuiltinBooleanLiteral; init(booleanLiteral value: BooleanLiteralType) }
@frozen public struct Bool: _ExpressibleByBuiltinBooleanLiteral, ExpressibleByBooleanLiteral {
    public typealias BooleanLiteralType = Bool
    public init(booleanLiteral value: Bool)
    @usableFromInline var _value: Builtin.Int1
    public init(_builtinBooleanLiteral value: Builtin.Int1)
}
public protocol _ExpressibleByBuiltinBooleanLiteral { init(_builtinBooleanLiteral value: Builtin.Int1) }
public protocol Error {}
public func _willThrowTyped<E>(_ error: E) where E: Error
public func _unexpectedError(_ error: __owned any Error, filenameStart: Builtin.RawPointer, filenameLength: Builtin.Word,
    filenameIsASCII: Builtin.Int1, line: Builtin.Word) -> Never
// module: H
import Swift
public class Obj {}
public class Sub: Obj {}
@frozen public enum Shape { case empty; case one(Obj); case two(Obj, Obj); case num(Int) }
@frozen public enum Plain { case red; case green; case blue }
@frozen public indirect enum Tree { case leaf; case node(Tree, Obj, Tree) }
@frozen public enum Either<L, R> { case left(L); case right(R) }
@frozen public indirect enum Chain<T> { case end; case link(T, Chain<T>) }
@frozen public enum Bad: Error { case small; case large(Obj) }
@frozen public struct Items { var _place: Obj; public mutating func next() -> Optional<Obj> }
public enum Growing { case first; case second(Obj) }
public func yes() -> Bool
public func no() -> Bool
public func a()
public func b()
public func c()
public func d()
public func use(_ o: Obj)
public func useInt(_ n: Int)
public func check(_ o: Obj) -> Bool
public func same(_ a: Obj, _ b: Obj) -> Bool
public func make() -> Obj
public func makeInt() -> Int
public func makeShape() -> Shape
public func makePlain() -> Plain
public func makeTree() -> Tree
public func makeGrowing() -> Growing
public func makeMaybe() -> Optional<Obj>
public func makePair() -> (Shape, Shape)
public func makeOne() -> Obj
public func makeAny() -> Any
public func makeItems() -> Items
public func makeBad() -> Bad
public func makeEither<T>(_ like: T) -> Either<T, Obj>
public func pairOf<T>(_ like: T) -> (Either<T, Obj>, Either<T, Obj>)
public func useAny<T>(_ value: T)
public func mayFail() throws -> Obj
public func mayFailBad() throws(Bad) -> Obj
public func mayFailMaybe() throws -> Optional<Obj>
public func fail() throws
public func failBad() throws
public func stop() -> Never
public func makeMaybeShape() -> Optional<Shape>
public func makeMixed() -> (Optional<Shape>, Plain)
public func makeNest() -> Either<Optional<Obj>, (Shape, Obj)>
public func makeDone() -> Either<(), Bad>
public func makeMaybeMaybe() -> Optional<Optional<Obj>>
public func makeChain<T>(_ like: T) -> Chain<T>
public func checkFails(_ o: Obj) throws -> Bool
public func yesFails() throws -> Bool

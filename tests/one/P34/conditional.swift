// Conformances with conditions, and of generic types.
protocol P { func p() -> Int }
protocol P2: P { func q() -> Int }
protocol A { associatedtype T; func make() -> T }
class C { init() {} }
struct Box<T> { var v: T }
extension Box: P where T: P { func p() -> Int { v.p() } }
extension Box: P2 where T: P2 { func q() -> Int { v.q() } }
struct Un<T>: P2 { func p() -> Int { 1 }; func q() -> Int { 2 } }
struct Gives<T>: A { var v: T; func make() -> T { v } }
struct Two<T, U> { var t: T; var u: U }
extension Two: P where T == Int, U: P { func p() -> Int { t + u.p() } }
struct Held<T> { var t: T }
extension Held: P where T: C { func p() -> Int { 3 } }
class Node<T>: P { init() {}; func p() -> Int { 4 } }
extension Array: P where Element: P { func p() -> Int { count } }
extension Box: Equatable where T: Equatable { static func == (a: Box<T>, b: Box<T>) -> Bool { a.v == b.v } }
public protocol V { func v() -> Int }
public protocol Open { associatedtype E: V; func open() -> E }
public struct Given<T: V>: Open { public func open() -> T { fatalError() } }
public struct Fixed<T>: Open { public func open() -> One { One() } }
public struct One: V { public func v() -> Int { 1 } }

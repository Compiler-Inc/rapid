import Foundation
public protocol A { func a(); func b(); var c: Int { get }; var d: Int { get set }; associatedtype T = Int; associatedtype U; init(); static func s(); subscript(x: Int) -> Int { get }; func g<X>(_ x: X); func h(_ x: Int); static func == (a: Self, b: Self) -> Bool }
extension A { public func a() {}; func b() {}; public var c: Int { 1 }; public var d: Int { get { 1 } set {} }; public init() { fatalError() }; public static func s() {}; public subscript(x: Int) -> Int { x }; public func g<X>(_ x: X) {}; public func h(_ x: String) {}; public static func == (a: Self, b: Self) -> Bool { true } }
public protocol B: A { func a(); func z() ; func e() }
extension B { public func a() {}; public func z() {} }
extension B where U == Int { public func e() {} }
@objc public protocol O { func a(); @objc optional func b(); var c: Int { get } }
public protocol P2: AnyObject { var x: Int { get set } ; func w() async; func t() throws(Er); }
public struct Er: Error {}
extension P2 { public var x: Int { get { 1 } set {} } }
public protocol M: Sendable { func f() }
public protocol E0 {}

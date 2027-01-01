// The functions of values.tt as source: the stock compiler's own object has to pass values.swift too.
import Foundation
public func number() -> Int { 42 }
public func negative() -> Int8 { -128 }
public func large() -> UInt64 { 18446744073709551615 }
public func fraction() -> Double { 1.1 }
public func half() -> Float { -0x1.8p3 }
public func yes() -> Bool { true }
public func text() -> String { "grüß dich, Welt" }
public func letter() -> Character { "é" }
public func wrap<T>(_ t: T) -> T? { t }
public func none<T>(_ t: T) -> T? { nil }
public func force<T>(_ t: T?) -> T { t! }
public func forceInt(_ n: Int?) -> Int { n! }
public func pair<T>(_ t: T, _ n: Int) -> (T, Int) { (t, n) }
public func first<T>(_ t: (T, Int)) -> T { t.0 }
public func array<T>(_ a: T, _ b: T) -> [T] { [a, b] }
public func empty() -> [Int] { [] }
public func set(_ a: String) -> Set<String> { [a, a] }
public func dictionary(_ a: String, _ n: Int) -> [String: Int] { [a: n] }
public func any<T>(_ t: T) -> Any { t }
public func anyInt(_ n: Int) -> Any { n }
public func isInt(_ x: Any) -> Bool { x is Int }
public func cast<T>(_ x: Any) -> T? { x as? T }
public func castForce<T>(_ x: Any) -> T { x as! T }
public func castInner<T>(_ x: Any?) -> T? { x as? T }
public func castError<T>(_ x: any Error) -> T? { x as? T }
public func castInts(_ x: [Any]) -> [Int]? { x as? [Int] }
public func isInts(_ x: [Any]) -> Bool { x is [Int] }
public func hashables(_ s: Set<String>) -> Set<AnyHashable> { s }
public func hashable<T: Hashable>(_ t: T) -> AnyHashable { t }
public func typeOf(_ x: Any) -> Any.Type { type(of: x) }
public func errorAsAny(_ x: any Error) -> Any { x }
public func box<T: Error>(_ t: T) -> any Error { t }
public func toCG(_ d: Double) -> CGFloat { d }
public func fromCG(_ c: CGFloat) -> Double { c }
public func erasePair(_ t: (Int, String)) -> (Any, Int?) { (t.1, t.0) }

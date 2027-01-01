// Types for uses.swift, compiled by the stock compiler.
import Foundation

public struct Tally { public var n = 0; public init() { }; public mutating func add(_ x: Int) { n += x } }
public struct Pair<A, B> { public var a: A, b: B; public init(_ a: A, _ b: B) { self.a = a; self.b = b } }
public func each<A, B>(_ a: A, _ b: B, _ body: ((A, B)) -> String) -> String { body((a, b)) }
public func three(_ body: ((Int, String, Double)) throws -> String) rethrows -> String { try body((1, "two", 3.5)) }

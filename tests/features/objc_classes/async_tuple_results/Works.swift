import Foundation
@MainActor @objc protocol Work { 
  func a(_ x: Int, name: String) async throws -> String
  func b(_ x: Int) async
  func c(_ f: @escaping @Sendable () -> Int, tail: String) async -> Int
  func d(_ x: Int, on y: NSNumber) async throws
}
@MainActor class W: NSObject, Work {
  let k: Int; init(_ k: Int) { self.k = k }
  func a(_ x: Int, name: String) async throws -> String { await Task.yield(); if x < 0 { throw NSError(domain: "neg", code: x) }; return "\(name)\(x + k)" }
  func b(_ x: Int) async { await Task.yield(); print("b", x, k) }
  func c(_ f: @escaping @Sendable () -> Int, tail: String) async -> Int { await Task.yield(); return f() + tail.count + k }
  func d(_ x: Int, on y: NSNumber) async throws { await Task.yield(); if x == y.intValue { throw URLError(.badURL) }; print("d", x, y) }
  @objc(goWith:completion:) func e(_ x: Int) async -> (Int, String) { (x + k, "e") }
}
final class V<T>: W { let t: T; init(_ t: T) { self.t = t; super.init(100) }
  override func a(_ x: Int, name: String) async throws -> String { let s = try await super.a(x, name: name); return "\(t)/" + s } 
  override func e(_ x: Int) async -> (Int, String) { let r = await super.e(x); return (r.0, r.1 + "\(t)") } }

public struct B4: Hashable { public var a: Int; public var b: Int; public var c: Int; public var d: Int
  public init(_ n: Int) { a = n; b = n + 1; c = n + 2; d = n + 3 } }
public struct B16: Hashable { public var a: B4; public var b: B4; public var c: B4; public var d: B4
  public init(_ n: Int) { a = B4(n); b = B4(n + 4); c = B4(n + 8); d = B4(n + 12) } }
public struct B64: Hashable { public var a: B16; public var b: B16; public var c: B16; public var d: B16
  public init(_ n: Int) { a = B16(n); b = B16(n + 16); c = B16(n + 32); d = B16(n + 48) } }
public struct B256: Hashable { public var a: B64; public var b: B64; public var c: B64; public var d: B64
  public init(_ n: Int) { a = B64(n); b = B64(n + 64); c = B64(n + 128); d = B64(n + 192) } }
public struct B1024: Hashable { public var a: B256; public var b: B256; public var c: B256; public var d: B256
  public init(_ n: Int) { a = B256(n); b = B256(n + 256); c = B256(n + 512); d = B256(n + 768) } }
public struct Empty: Hashable { public init() {} }
public struct Odd: Hashable { public var a: Int8; public var b: Int32; public var c: Int8; public init(_ n: Int8) { a = n; b = Int32(n) * 1000; c = n } }
public final class Ref: Hashable {
  nonisolated(unsafe) public static var live = 0
  public let n: Int
  public init(_ n: Int) { self.n = n; Ref.live += 1 }
  deinit { Ref.live -= 1 }
  public static func == (a: Ref, b: Ref) -> Bool { a.n == b.n }
  public func hash(into h: inout Hasher) { h.combine(n) }
}
public enum Choice: Hashable { case none, some(Ref), text(String) }
public struct V {
  public var raw: [Int]
  public var note: String = "-"
  public init(_ raw: [Int]) { self.raw = raw }
  public subscript(e: Empty) -> Int { get { raw[0] } set { raw[0] = newValue } }
  public subscript(big b: B1024, e: Empty, s: String) -> Int { get { raw[0] + b.d.d.d.d.d } set { raw[0] = newValue - b.d.d.d.d.d; note = s } }
  public subscript<K: Hashable>(any k: K) -> String { get { "\(K.self) \(note)" } set { note = newValue } }
  public subscript<K: Hashable, L: Hashable>(two k: K, l: L) -> K { get { k } set { note = "\(newValue) \(l)" } }
  public subscript(x: Int8, o: Odd, y: Bool, r: Ref, c: Choice) -> Int { get { Int(x) + Int(o.b) + (y ? 1 : 0) + r.n } set { raw[0] = newValue } }
  public subscript(f: Float, d: Double) -> Double { Double(f) + d }
}
public struct Grid<T> {
  public var t: T
  public subscript(r: Ref, s: String) -> T { get { t } set { t = newValue } }
  public subscript<K: Hashable>(k: K) -> String { "\(K.self) \(T.self)" }
}

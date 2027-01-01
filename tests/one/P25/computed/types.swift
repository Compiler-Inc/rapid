nonisolated(unsafe) var store = 40
nonisolated(unsafe) public var log: [String] = []
public struct V {
  public var raw: [Int]
  public var watched: Int = 0 { didSet { log.append("watched \(oldValue) \(watched)") } }
  public var action: () -> Int
  public let fixed: (Int) -> Int
  public var kind: Any.Type
  public lazy var late: Int = 5
  public init(_ raw: [Int]) { self.raw = raw; action = { raw.count }; fixed = { $0 + 1 }; kind = Int.self }
  public var total: Int { raw.reduce(0, +) }
  public var first: Int { get { raw[0] } set { raw[0] = newValue } }
  public var shared: Int { get { store } nonmutating set { store = newValue } }
  public private(set) var limited: Int { get { raw[1] } set { raw[1] = newValue } }
  public subscript(at i: Int) -> Int { get { raw[i] } set { raw[i] = newValue } }
  public subscript(name s: String, times n: Int8, more a: [String]) -> String { String(repeating: s, count: Int(n)) + a.joined() }
  public subscript(maybe s: String?) -> Int { get { s == nil ? -1 : raw[0] } set { if s != nil { raw[0] = newValue } } }
}
public class Node {
  public var v: Int = 1
  public var title: String { get { "node \(v)" } set { v = newValue.count } }
  public final var count: Int { v * 2 }
  public final var watched: Int = 0 { willSet { log.append("will \(newValue)") } }
  public weak var next: Node?
  public final weak var last: Node?
  public final var handler: () -> Int = { 3 }
  public subscript(key s: String) -> Int { get { v + s.count } set { v = newValue - s.count } }
  public init() {}
}
public class Leaf: Node {
  public override var v: Int { get { super.v + 1000 } set { super.v = newValue } }
  public final var plain: Int = 8
  public final var act: () -> Int = { 4 }
}

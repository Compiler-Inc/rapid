open class Wide {
  public init() {}
  public convenience init(a: Int) { self.init(); v1 = a }
  public required init(b: String) { v2 = b }
  public func m1() {}
  private func hidden() {}
  public class func made() -> Int { 1 }
  public static func fixed() -> Int { 1 }
  public final func last() {}
  public var v1: Int = 1
  public let c: Int = 5
  public subscript(i: Int) -> Int { get { v1 + i } set { v1 = newValue - i } }
  private var secret: Int8 = 1
  public var v2: String = "v2"
  public func generic<T>(_ t: T) -> T { t }
  public var o: Int { v1 * 3 }
  public func waits() async {}
  public var observed: Int = 0 { didSet { v1 += 100 } }
  public class var shared: Int { get { 8 } set {} }
  public var v3: Int = 33
  public final var plain: Int8 = 3
  deinit {}
}
public class WideSub: Wide {
  public var extra: Int = 12
  public override var v2: String { get { super.v2 + " sub" } set { super.v2 = newValue + "+" } }
  public final var more: String = "more"
  public final var act: () -> Int = { 4 }
}
public class WideLast: WideSub {
  public var third: String = "third"
  public override var v3: Int { didSet { third += "!" } }
  public final weak var up: Wide?
}
open class General<T, U: Hashable> {
  public init(_ t: T, _ u: U) { self.t = t; self.u = u }
  public func m() {}
  public var t: T
  public final var u: U
  public subscript(k: U) -> T { get { t } set { t = newValue } }
  public var size: Int { "\(T.self)".utf8.count }
  public final let id: Int = 4
}
public final class Special: General<Int, String> { public var own: Int = 15; public var fun: () -> Int = { 7 } }
public actor Agent {
  public var state: Int = 1
  public let id: Int = 4
  public let name: String = "agent"
  public nonisolated var shown: String { name + "!" }
  public init() {}
}
public actor GAgent<T: Sendable> {
  public var state: Int = 1
  public let t: T
  public let id: Int = 5
  public init(_ t: T) { self.t = t }
}
public struct St {
  nonisolated(unsafe) public static var stored: Int = 3
  public static var made: String { get { "made \(stored)" } set { stored = newValue.utf8.count } }
  public init() {}
}

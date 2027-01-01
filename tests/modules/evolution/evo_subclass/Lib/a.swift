open class Base { public var n: Int; public init(n: Int) { self.n = n }
  open func run() -> String { "base \(n)" }
  open var size: Int { n } }
public func drive(_ b: Base) -> String { "\(b.run()) \(b.size)" }

open class Base { var pad = [1.5]; public var n: Int; public init(n: Int) { self.n = n }
  open func fresh() -> Int { 1 }
  open func run() -> String { "base2 \(n) \(fresh())" }
  open var size: Int { n } }
public func drive(_ b: Base) -> String { "\(b.run()) \(b.size)" }

open class Base2 { var pad = 9 ; public init() {}; open func newer() {} }
open class Node: Base2 { var first = "f"; public let tag: String; var secret = 1; public var value: Int
  public init(value: Int, tag: String) { self.value = value; self.tag = tag }
  open func added() {}
  open var size: Int { 11 }
  open func describe() -> String { "Node2 \(value) \(tag) \(secret)" }
  public final func fixed() -> Int { value * 2 }
  open class func make() -> Node { Node(value: 0, tag: "made") }
   }
public final class Leaf: Node { public override func describe() -> String { "Leaf " + super.describe() } }

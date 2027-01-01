open class Node { public var value: Int; public let tag: String; var secret = 1
  public init(value: Int, tag: String) { self.value = value; self.tag = tag }
  open func describe() -> String { "Node \(value) \(tag) \(secret)" }
  open var size: Int { 1 }
  public final func fixed() -> Int { value * 2 }
  open class func make() -> Node { Node(value: 0, tag: "made") }
   }
public final class Leaf: Node { public override func describe() -> String { "Leaf " + super.describe() } }

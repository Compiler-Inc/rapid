open class A { public let t: String
    public required init(_ x: Int, _ s: String) { t = "A\(x)\(s)" }
    public init?(n: Int) { if n < 0 { return nil }; t = "n\(n)" } }
open class B: A {
    public required init(_ x: Int?, _ s: String?) { super.init((x ?? 100) + 1, s ?? "none") }
    public override init(n: Int?) { super.init(n ?? 9, "over") } }
public func make(_ t: A.Type) { print(t.init(3, "three").t) }

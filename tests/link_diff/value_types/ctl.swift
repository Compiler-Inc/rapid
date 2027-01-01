public struct Ctl {
    public enum Rel { case x, y, z }
    public let rel: Rel
    public let busy: Bool
    public init(rel: Rel, busy: Bool) { self.rel = rel; self.busy = busy }
}

/* Built with library evolution: its class and its protocol are called through dispatch functions. */
open class Root {
    var stored: Int64
    public init(_ n: Int64) { stored = n }
    open func go(_ k: Int64) async -> Int64 { await Task.yield(); return stored &* 3 &+ k }
    open var p: Int64 { get { stored } set { stored = newValue &+ 1 } }
}
public protocol Step {
    func go(_ k: Int64) async -> Int64
    var p: Int64 { get set }
}

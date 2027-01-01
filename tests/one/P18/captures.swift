// The source of captures.tt, for the names of the stock compiler.
class Box { func poke() {} }
func now(_ f: () -> Int) -> Int { f() }
func later(_ f: @escaping () -> Int) {}
func run(_ f: @escaping () -> ()) {}
func zero() -> Int { 0 }
func none() { later { now { zero() } } }
func value_now(_ n: Int) -> Int { now { n } }
func value_later(_ n: Int, _ b: Box) { later { b.poke(); return n } }
func object_now(_ b: Box) -> Int { now { b.poke(); return zero() } }
func shared(_ n: Int) { var x = n; later { x } }
func address(_ n: inout Int) -> Int { now { n } }
func weakly(_ b: Box) { run { [weak w = b] in } }
func unownedly(_ b: Box) { run { [unowned u = b] in }; run { [unowned(unsafe) m = b] in } }
func generic<T>(_ t: T) -> () -> T { { t } }
func nested(_ n: Int, _ b: Box) { run { later { _ = b; return n } } }

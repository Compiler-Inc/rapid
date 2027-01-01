// A weak capture is a variable of the closure: a concurrent closure in there may not even read it, unless it runs on a global actor.
@MainActor final class OnMain { var n = 1; func go() {} }
func at(_ f: @escaping @Sendable () -> Void) {}
func weakShared(_ s: OnMain) { at { [weak s] in at { print(s as Any) } } }
func weakSharedSet(_ s: OnMain) { at { [weak s] in s = nil; at { print(s as Any) } } }
func onMainIn(_ s: OnMain) { at { [weak s] in at { Task { @MainActor in s?.go() } } } }
@MainActor func fromMainVar() { var n = 0; n = 1; at { Task { @MainActor in n = 3; at { print(n) } } } }

// Closures that change their type on the way, and weak captures that a closure inside takes on.
class Box { var n = 0 }
@MainActor final class OnMain { var n = 1; func go() {}
    func value() { let t: Task<Int, any Error> = Task { self.n }; _ = t }
    func calls() { let b = { 1 }; let t: Task<Int, any Error> = Task { b() }; _ = t }
    func box(_ b: Box) { let t: Task<Void, any Error> = Task { b.n = 1 }; _ = t; b.n = 2 }
    func away(_ b: Box) { let t: Task<Void, any Error> = Task { @concurrent in b.n = 1 }; _ = t; b.n = 2 }
}
actor Own { var n = 1; func value() { let t: Task<Int, any Error> = Task { self.n }; _ = t } }
func at(_ f: @escaping @Sendable () -> Void) {}
func taken(_ b: Box) { let t: Task<Int, any Error> = Task { b.n }; _ = t }
func fresh() { let b = Box(); let t: Task<Int, any Error> = Task { b.n }; _ = t }
func later() { let b = Box(); let t: Task<Int, any Error> = Task { b.n }; _ = t; b.n = 1 }
func weakTwice(_ s: OnMain) { let f = { [weak s] in Task { print(s as Any) }; Task { print(s as Any) } }; f() }
func weakMain(_ s: OnMain) { let f = { [weak s] in Task { @MainActor in s?.go() }; print(s as Any) }; f() }
func weakDeep(_ s: OnMain) { at { [weak s] in Task { Task { @MainActor in s?.go() } } } }
func weakSet(_ s: OnMain) { let f = { [weak s] in Task { print(s as Any) }; s = nil }; f() }
func weakSetThere(_ s: OnMain) { let f = { [weak s] in Task { @MainActor in s = nil }; print(s as Any) }; f() }
func weakBox(_ s: Box) { let f = { [weak s] in Task { print(s as Any) } }; f() }
func weakLocal(_ s: OnMain) { weak var w = s; Task { @MainActor in w?.go() }; print(w as Any) }
func weakLocalLet(_ s: OnMain) { weak let w = s; Task { @MainActor in w?.go() }; print(w as Any) }
func weakLocalOnce(_ s: OnMain) { weak var w = s; Task { print(w as Any) } }
func onMainIn(_ s: OnMain) { at { [weak s] in at { Task { @MainActor in s?.go() } } } }
func onMainVar() { var n = 0; n = 1; at { Task { @MainActor in print(n) } } }

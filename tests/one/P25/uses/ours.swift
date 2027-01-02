func order(_ s: inout S, _ k: WritableKeyPath<S, Int>) { s[keyPath: note("path", k)] = note("value", 5) }
func orderObject(_ r: Ref, _ k: ReferenceWritableKeyPath<Ref, Int>) { note("base", r)[keyPath: note("path", k)] = note("value", 6) }
func readFirst(_ s: inout S, _ k: KeyPath<S, Int>) -> Int { s[keyPath: replace(&s, k)] }
func readLast(_ s: S, _ t: inout S, _ k: WritableKeyPath<S, Int>) -> Int { s[keyPath: same(&t, k)] }
func part(_ s: inout S, _ k: WritableKeyPath<S, In>) { s[keyPath: k].x = 21 }
func partOfPart(_ s: inout S, _ k: WritableKeyPath<S, In>, _ l: WritableKeyPath<In, String>) { s[keyPath: k][keyPath: l] = "deep" }
func inside(_ s: inout S, _ l: WritableKeyPath<In, Int>) { bump(&s.j[keyPath: l]) }
func throwing(_ s: inout S, _ k: WritableKeyPath<S, Int>, _ fail: Bool) throws { try risky(&s[keyPath: k], fail) }
func throwingObject(_ r: Ref, _ k: ReferenceWritableKeyPath<Ref, Int>, _ fail: Bool) throws { try risky(&r[keyPath: k], fail) }
func both(_ s: inout S, _ t: inout S, _ k: WritableKeyPath<S, Int>, _ l: WritableKeyPath<S, String>) { swapBoth(&s[keyPath: k], &t[keyPath: l]) }
func take(_ s: S, _ k: KeyPath<S, Ref>) -> Ref { s[keyPath: k] }
func ignored(_ s: S, _ k: KeyPath<S, Ref>) { _ = s[keyPath: k] }
func give(_ s: inout S, _ k: WritableKeyPath<S, Ref>, _ r: Ref) { s[keyPath: k] = r }
func giveAny<R, V>(_ r: R, _ k: ReferenceWritableKeyPath<R, V>, _ v: V) { r[keyPath: k] = v }
func modifyAny<R>(_ r: inout R, _ k: WritableKeyPath<R, Int>) { bump(&r[keyPath: k]) }
func sent(_ s: S, _ k: KeyPath<S, Int> & Sendable) -> Int { s[keyPath: k] }
func lens(_ l: Lens<S>) -> Lens<String> { l.i.name }
func proxySet(_ p: Proxy<S>, _ i: In) { p.i = i }
func proxyBump(_ p: Proxy<In>) { bump(&p.x) }

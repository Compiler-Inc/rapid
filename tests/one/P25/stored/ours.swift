func sA() -> WritableKeyPath<S, Int8> { \S.a }
func sK() -> KeyPath<S, Int> { \S.k }
func sName() -> WritableKeyPath<S, String> { \S.n.name }
func sChain() -> KeyPath<S, Int?> { \S.o?.b }
func sForce() -> WritableKeyPath<S, Int> { \S.o!.b }
func sTuple() -> WritableKeyPath<S, String> { \S.t.1 }
func sSelf() -> WritableKeyPath<S, S> { \S.self }
func baseW() -> ReferenceWritableKeyPath<Base, Int> { \Base.w }
func baseZ() -> KeyPath<Base, String> { \Base.z }
func baseSI() -> ReferenceWritableKeyPath<Base, Int> { \Base.s.i }
func extra() -> ReferenceWritableKeyPath<Derived, String> { \Derived.extra }
func boxT() -> WritableKeyPath<Box<String>, String> { \Box<String>.t }
func boxLast() -> WritableKeyPath<Box<String>, Int> { \Box<String>.last }
func gboxT() -> ReferenceWritableKeyPath<GBox<String>, String> { \GBox<String>.t }
func gboxN() -> ReferenceWritableKeyPath<GBox<String>, Int> { \GBox<String>.n }
func read(_ s: S, _ k: KeyPath<S, String>) -> String { s[keyPath: k] }
func readInt(_ c: Base, _ k: ReferenceWritableKeyPath<Base, Int>) -> Int { c[keyPath: k] }
func write(_ s: inout S, _ k: WritableKeyPath<S, String>, _ v: String) { s[keyPath: k] = v }
func writeInt(_ c: Base, _ k: ReferenceWritableKeyPath<Base, Int>, _ v: Int) { c[keyPath: k] = v }
func change(_ s: inout S, _ k: WritableKeyPath<S, Int>) { bump(&s[keyPath: k]) }
func changeObject(_ c: Base, _ k: ReferenceWritableKeyPath<Base, Int>) { bump(&c[keyPath: k]) }
func readAny<R, V>(_ r: R, _ k: KeyPath<R, V>) -> V { r[keyPath: k] }
func writeAny<R, V>(_ r: inout R, _ k: WritableKeyPath<R, V>, _ v: V) { r[keyPath: k] = v }

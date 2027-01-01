// library
struct S { var a: Int; var c: Int { return a }; var o: S2?; subscript(i: Int) -> Int { get { return i } } }
struct S2 { let b: Int }
class C { var v: Int; final var w: Int; init(_ x: Int) { v = x; w = x } }
func one() -> WritableKeyPath<S, Int> { return \S.a }
func two() -> KeyPath<S, Int> { return \S.c }
func three() -> KeyPath<S, Int?> { return \S.o?.b }
func four() -> ReferenceWritableKeyPath<C, Int> { return \C.v }
func five() -> ReferenceWritableKeyPath<C, Int> { return \C.w }
func six(_ i: Int) -> KeyPath<S, Int> { return \S.[i] }
func seven() -> (S) -> Int { return \S.a }
func get(_ s: S, _ k: KeyPath<S, Int>) -> Int { return s[keyPath: k] }
func put(_ s: inout S, _ k: WritableKeyPath<S, Int>, _ v: Int) { s[keyPath: k] = v }
func ref(_ c: C, _ k: ReferenceWritableKeyPath<C, Int>, _ v: Int) { c[keyPath: k] = v }
@dynamicMemberLookup struct D {
  var s: S
  subscript(dynamicMember k: WritableKeyPath<S, Int>) -> Int { get { return s[keyPath: k] } set { s[keyPath: k] = newValue } }
}
func dyn(_ d: D) -> Int { return d.a }
func dynSet(_ d: inout D, _ v: Int) { d.a = v }

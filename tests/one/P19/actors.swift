// The source of actors.tt: reads of what belongs to the main actor from elsewhere, and an init accessor beside a nonmutating setter.
func n() -> Int { return n() }
struct S { var a: Int; var b: Int }
@MainActor var number: Int = n()
@MainActor var maybe: S? = nil
@MainActor final class K { static let shared: K = K(n()); var i: Int; var s: S?; init(_ x: Int) { i = x; s = nil } }
func variable() async -> Int { return await number }
func constant() async -> Int { return await K.shared.i }
func optional() async -> Int? { return await maybe?.a }
func member(_ k: K) async -> Int? { return await k.s?.b }
struct Init { var _x: Int; var y: Int
  var x: Int { @storageRestrictions(initializes: _x) init { _x = newValue } get { return _x } nonmutating set { } }
  init(_ v: Int) { x = v; y = v } }

import Foundation
@globalActor struct Store { actor Impl { var n = 0 }; static let shared = Impl() }
@globalActor actor Own { static let shared = Own(); var n = 1
  nonisolated func see() -> Int { assumeIsolated { $0.n } }
  func check() { assertIsolated(); preconditionIsolated("x") } }
@Store func put() { Store.assertIsolated(); Store.preconditionIsolated("m") }
@Own func get() { Own.assertIsolated() }
func use<G: GlobalActor>(_ g: G.Type) -> G.ActorType { G.shared }
let a = use(Store.self)
let b = Own().see()
let c = MainActor.assumeIsolated { 5 }
let d = Own.sharedUnownedExecutor
let e = use(Own.self)

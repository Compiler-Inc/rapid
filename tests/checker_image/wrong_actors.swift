struct Store { actor Impl { var n = 0 }; static let shared = Impl() }
func use<G: GlobalActor>(_ g: G.Type) -> G.ActorType { G.shared }
func f() { Store.assertIsolated() }
let a = use(Store.self)

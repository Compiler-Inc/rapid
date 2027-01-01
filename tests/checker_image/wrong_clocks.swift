protocol Scale { associatedtype Unit }
struct Weight { static let gram = Weight() }
struct Kitchen: Scale { typealias Unit = Weight }
struct Shop: Scale { typealias Unit = Int }
func measure<S: Scale>(_ unit: S.Unit, on scale: S = Kitchen()) -> S { scale }
let a = measure(.ounce)
let b = measure(.gram, on: Shop())
func rest() async throws { try await Task.sleep(for: .fortnights(3)) }
let c: Shop = measure(.gram)

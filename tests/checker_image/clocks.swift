import Foundation
func rest() async throws -> Int {
    try await Task.sleep(for: .milliseconds(3))
    try await Task.sleep(for: .seconds(1), tolerance: .seconds(2))
    try await Task.sleep(for: .milliseconds(3), clock: .suspending)
    return 1
}
protocol Scale { associatedtype Unit }
struct Weight { static let gram = Weight(); static func grams(_ n: Int) -> Weight { Weight() } }
struct Kitchen: Scale { typealias Unit = Weight }
struct Shop: Scale { typealias Unit = Int }
extension Scale where Self == Kitchen { static var kitchen: Kitchen { Kitchen() } }
func measure<S: Scale>(_ unit: S.Unit, times: Int = 1, on scale: S = Kitchen()) -> S { scale }
let a = measure(.gram)
let b = measure(.grams(3), times: 2)
let c = measure(.gram, on: .kitchen)
let d = measure(4, on: Shop())

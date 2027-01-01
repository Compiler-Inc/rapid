import Observation

@Observable
final class Basket {
    var count: Int = 2
    var owner: String
    var weight: Double = 0.25

    init(owner: String) {
        self.owner = owner
    }

    func add(_ n: Int, weight extra: Double) {
        count += n
        weight += extra
    }
}

import Observation

@Observable
final class Model {
    var status = Status.idle
    private(set) var failure = Status.failed("none")
    var window = Window()
    var wide = Window.wide
    var limit = Shared.main.limit * 2
    var names = startingNames()
    var ratio = -0.5
    var pair = (1, "one")
    var last = Optional<Window>.none
    var isOver = Shared.main.limit > 10
    @ObservationIgnored var calls = Window.wide.size
    @ObservationIgnored var hidden = Status.busy

    init() {}

    init(status: Status, limit: Int) {
        self.status = status
        self.limit = limit
    }

    func fail(_ why: String) {
        failure = .failed(why)
        status = failure
        calls += 1
    }
}
